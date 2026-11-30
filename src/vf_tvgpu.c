/*
 * tvgpu: deinterlace and scale up a standard-definition picture on the TV's graphics chip.
 *
 * Written for the Hisense VIDAA TVs' live TV relay (hdhr-relay). The TV's own handling of 576i through
 * its media player leaves faces fuzzy, and it scales 1080-line pictures far better than smaller ones.
 * Doing the deinterlacing and the scaling to 1920x1080 on the processor cannot keep up with live TV;
 * the graphics chip does both in about 11 ms a picture.
 *
 * The TV's graphics library exists only for 32-bit programs, and this converter is built 64-bit (its
 * encoder is the only one fast enough for 1920x1080 at 50 pictures a second). So the graphics work is
 * done by a small 32-bit program, tvgpu-helper (see src/tvgpu_helper.c), which this filter starts and
 * shares a piece of memory with: the filter puts each frame in, says which field to show first, and
 * takes two finished pictures out. For every interlaced frame in, two progressive pictures come out
 * (50 a second from 25).
 *
 * Options: w, h (output size for a 16:9 picture, default 1920x1080; a 4:3 picture comes out h*4/3
 * wide), sharp (0 to 1, default 0), helper (path of tvgpu-helper), display (1: the helper shows the
 * pictures directly on the TV's video plane, and only small blank frames are passed on).
 *
 * This file is offered under the same licence as FFmpeg (LGPL 2.1 or later).
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>

#include "libavutil/common.h"
#include "libavutil/imgutils.h"
#include "libavutil/internal.h"
#include "libavutil/mem.h"
#include "libavutil/opt.h"
#include "libavutil/pixdesc.h"
#include "avfilter.h"
#include "filters.h"
#include "formats.h"
#include "video.h"

typedef struct TvGpuContext {
    const AVClass *class;
    int out_w, out_h;               /* options */
    float sharp;
    char *helper;
    int display;                    /* pictures go straight to the TV's video plane; only small blank frames are passed on */

    int w, h, in_w, in_h;           /* sizes in use */
    int ready, failed;
    pid_t pid;
    int to_helper, from_helper;
    uint8_t *shm;
    size_t shm_size, in_size, out_size;
    char shm_path[64];
    int64_t last_pts, last_delta;
    AVFrame *pending;               /* the frame the helper is working on; its pictures are collected next time */
    int64_t pending_half;
    int sent;                       /* frames handed to the helper so far */
} TvGpuContext;

#define OFFSET(x) offsetof(TvGpuContext, x)
#define FLAGS (AV_OPT_FLAG_VIDEO_PARAM | AV_OPT_FLAG_FILTERING_PARAM)
static const AVOption tvgpu_options[] = {
    { "w",      "output width for a 16:9 picture", OFFSET(out_w),  AV_OPT_TYPE_INT,    { .i64 = 1920 }, 16, 3840, FLAGS },
    { "h",      "output height",                   OFFSET(out_h),  AV_OPT_TYPE_INT,    { .i64 = 1080 }, 16, 2160, FLAGS },
    { "sharp",  "sharpening, 0 (none) to 1",       OFFSET(sharp),  AV_OPT_TYPE_FLOAT,  { .dbl = 0 },    0,  1,    FLAGS },
    { "helper", "path of the tvgpu-helper program", OFFSET(helper), AV_OPT_TYPE_STRING, { .str = "/APPS/hdhr/tvgpu-helper" }, 0, 0, FLAGS },
    { "display", "show the pictures directly on the TV's video plane (blank frames are passed on)", OFFSET(display), AV_OPT_TYPE_BOOL, { .i64 = 0 }, 0, 1, FLAGS },
    { NULL }
};
AVFILTER_DEFINE_CLASS(tvgpu);

static int tvgpu_read_byte(int fd)
{
    char c;
    ssize_t r;
    do {
        r = read(fd, &c, 1);
    } while (r < 0 && errno == EINTR);
    return r == 1 ? c : -1;
}

/* Starts the helper on the first frame, when the picture size is known. */
static int tvgpu_start(AVFilterContext *ctx, int in_w, int in_h)
{
    TvGpuContext *s = ctx->priv;
    int down[2], up[2], fd;
    char a[5][16];

    s->in_w = in_w;
    s->in_h = in_h;
    s->in_size = (size_t)in_w * in_h * 3 / 2;
    s->out_size = (size_t)s->w * s->h * 3 / 2;
    s->shm_size = s->in_size + 4 * s->out_size;         /* two pairs of output pictures, used in turn */
    snprintf(s->shm_path, sizeof(s->shm_path), "/dev/shm/tvgpu-%d", (int)getpid());
    fd = open(s->shm_path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || ftruncate(fd, s->shm_size) < 0) {
        av_log(ctx, AV_LOG_ERROR, "the shared memory file %s could not be made\n", s->shm_path);
        if (fd >= 0)
            close(fd);
        return AVERROR(errno);
    }
    s->shm = mmap(NULL, s->shm_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (s->shm == MAP_FAILED) {
        s->shm = NULL;
        return AVERROR(ENOMEM);
    }
    if (pipe(down) < 0 || pipe(up) < 0)
        return AVERROR(errno);
    snprintf(a[0], 16, "%d", in_w);
    snprintf(a[1], 16, "%d", in_h);
    snprintf(a[2], 16, "%d", s->w);
    snprintf(a[3], 16, "%d", s->h);
    snprintf(a[4], 16, "%.3f", s->sharp);
    s->pid = fork();
    if (s->pid < 0)
        return AVERROR(errno);
    if (s->pid == 0) {
        dup2(down[0], 0);
        dup2(up[1], 1);
        close(down[0]); close(down[1]); close(up[0]); close(up[1]);
        execl(s->helper, "tvgpu-helper", a[0], a[1], a[2], a[3], a[4], s->shm_path, s->display ? "display" : (char *)NULL, (char *)NULL);
        _exit(127);
    }
    close(down[0]);
    close(up[1]);
    if (s->display && getenv("TVGPU_AUDIO_FD")) {
        /* the sound pipe's reading end is the helper's alone: with our copy closed, the sound output
         * fails at once if the helper goes away, instead of waiting on a pipe nobody reads */
        close(atoi(getenv("TVGPU_AUDIO_FD")));
    }
    s->to_helper = down[1];
    s->from_helper = up[0];
    if (tvgpu_read_byte(s->from_helper) != 'R') {
        av_log(ctx, AV_LOG_ERROR, "%s did not start (is it there, and is the graphics library on the library path?)\n", s->helper);
        return AVERROR_EXTERNAL;
    }
    unlink(s->shm_path);                        /* both sides have it open: nothing is left behind if we are killed */
    s->shm_path[0] = 0;
    s->ready = 1;
    av_log(ctx, AV_LOG_INFO, "deinterlacing and scaling %dx%d to %dx%d on the graphics chip\n", in_w, in_h, s->w, s->h);
    return 0;
}

/* Makes the two output frames for input frame `in` from the pair of pictures the helper wrote. */
static int tvgpu_emit(AVFilterContext *ctx, const AVFrame *in, int64_t half, int pair)
{
    TvGpuContext *s = ctx->priv;
    AVFilterLink *outlink = ctx->outputs[0];
    int i, ret = 0;

    for (i = 0; i < 2 && ret >= 0; i++) {
        const uint8_t *src = s->shm + s->in_size + (pair * 2 + i) * s->out_size;
        AVFrame *out = ff_get_video_buffer(outlink, outlink->w, outlink->h);
        if (!out)
            return AVERROR(ENOMEM);
        av_frame_copy_props(out, in);
        out->width = outlink->w;
        out->height = outlink->h;
        out->sample_aspect_ratio = outlink->sample_aspect_ratio;
        out->flags &= ~(AV_FRAME_FLAG_INTERLACED | AV_FRAME_FLAG_TOP_FIELD_FIRST);
#if FF_API_INTERLACED_FRAME
FF_DISABLE_DEPRECATION_WARNINGS
        out->interlaced_frame = 0;
        out->top_field_first = 0;
FF_ENABLE_DEPRECATION_WARNINGS
#endif
        out->pts = in->pts == AV_NOPTS_VALUE ? AV_NOPTS_VALUE : in->pts * 2 + i * half;
        out->duration = half;
        if (s->display) {
            /* the picture is already on the screen: a small grey frame keeps the rest of the chain running */
            int p;
            for (p = 0; p < 3; p++)
                memset(out->data[p], 128, (size_t)out->linesize[p] * (p ? outlink->h / 2 : outlink->h));
        } else {
            av_image_copy_plane(out->data[0], out->linesize[0], src, s->w, s->w, s->h);
            av_image_copy_plane(out->data[1], out->linesize[1], src + (size_t)s->w * s->h, s->w / 2, s->w / 2, s->h / 2);
            av_image_copy_plane(out->data[2], out->linesize[2], src + (size_t)s->w * s->h * 5 / 4, s->w / 2, s->w / 2, s->h / 2);
        }
        ret = ff_filter_frame(outlink, out);
    }
    return ret;
}

static int tvgpu_filter_frame(AVFilterLink *inlink, AVFrame *in)
{
    AVFilterContext *ctx = inlink->dst;
    TvGpuContext *s = ctx->priv;
    int interlaced = !!(in->flags & AV_FRAME_FLAG_INTERLACED);
    int first = (in->flags & AV_FRAME_FLAG_TOP_FIELD_FIRST) ? 0 : 1;
    struct { int32_t field[2]; int64_t pts_us; } cmd;
    int64_t pts = in->pts, half, prev_half;
    AVFrame *prev;
    int ret = 0;

    if (s->failed) {
        av_frame_free(&in);
        return AVERROR_EXTERNAL;
    }
    if (!s->ready && (ret = tvgpu_start(ctx, in->width, in->height)) < 0) {
        s->failed = 1;
        av_frame_free(&in);
        return ret;
    }
    if (in->width != s->in_w || in->height != s->in_h) {
        av_log(ctx, AV_LOG_ERROR, "the picture size changed mid-stream\n");
        av_frame_free(&in);
        return AVERROR_PATCHWELCOME;
    }

    /* The helper has had the previous frame since the last call: wait until its pictures are done. */
    prev = s->pending;
    prev_half = s->pending_half;
    s->pending = NULL;
    if (prev && tvgpu_read_byte(s->from_helper) != 'D') {
        av_log(ctx, AV_LOG_ERROR, "the graphics helper stopped\n");
        s->failed = 1;
        av_frame_free(&prev);
        av_frame_free(&in);
        return AVERROR_EXTERNAL;
    }

    /* Hand over this frame at once, so the graphics chip works on it while the previous frame's
     * pictures are copied out and passed on below (the helper writes to the other pair of pictures). */
    av_image_copy_plane(s->shm, s->in_w, in->data[0], in->linesize[0], s->in_w, s->in_h);
    av_image_copy_plane(s->shm + (size_t)s->in_w * s->in_h, s->in_w / 2, in->data[1], in->linesize[1], s->in_w / 2, s->in_h / 2);
    av_image_copy_plane(s->shm + (size_t)s->in_w * s->in_h * 5 / 4, s->in_w / 2, in->data[2], in->linesize[2], s->in_w / 2, s->in_h / 2);
    cmd.field[0] = interlaced ? first : -1;
    cmd.field[1] = interlaced ? first ^ 1 : -1;
    cmd.pts_us = pts == AV_NOPTS_VALUE ? 0 : av_rescale_q(pts, inlink->time_base, AV_TIME_BASE_Q);
    if (write(s->to_helper, &cmd, sizeof(cmd)) != sizeof(cmd)) {
        av_log(ctx, AV_LOG_ERROR, "the graphics helper stopped\n");
        s->failed = 1;
        av_frame_free(&prev);
        av_frame_free(&in);
        return AVERROR_EXTERNAL;
    }
    s->sent++;

    /* output times count in half input ticks; the second picture sits half a frame after the first */
    if (pts != AV_NOPTS_VALUE && s->last_pts != AV_NOPTS_VALUE && pts > s->last_pts)
        s->last_delta = pts - s->last_pts;
    half = in->duration > 0 ? in->duration : s->last_delta > 0 ? s->last_delta : 1;
    if (pts != AV_NOPTS_VALUE)
        s->last_pts = pts;
    if (s->display) {
        /* The helper shows the pictures itself, when their time comes. It answers as soon as it has
         * taken the frame into its queue, and small blank frames go on down the chain in its place. */
        if (tvgpu_read_byte(s->from_helper) != 'D') {
            av_log(ctx, AV_LOG_ERROR, "the graphics helper stopped\n");
            s->failed = 1;
            av_frame_free(&in);
            return AVERROR_EXTERNAL;
        }
        ret = tvgpu_emit(ctx, in, half, 0);
        av_frame_free(&in);
        return ret;
    }
    s->pending = in;
    s->pending_half = half;

    if (prev) {
        ret = tvgpu_emit(ctx, prev, prev_half, (s->sent - 2) & 1);
        av_frame_free(&prev);
    }
    return ret;
}

/* At the end of the stream the last frame's pictures are still with the helper. */
static int tvgpu_request_frame(AVFilterLink *outlink)
{
    AVFilterContext *ctx = outlink->src;
    TvGpuContext *s = ctx->priv;
    int ret = ff_request_frame(ctx->inputs[0]);

    if (ret == AVERROR_EOF && s->pending) {
        AVFrame *last = s->pending;
        s->pending = NULL;
        ret = tvgpu_read_byte(s->from_helper) == 'D' ? tvgpu_emit(ctx, last, s->pending_half, (s->sent - 1) & 1) : AVERROR_EXTERNAL;
        av_frame_free(&last);
    }
    return ret;
}

static int tvgpu_config_output(AVFilterLink *outlink)
{
    AVFilterContext *ctx = outlink->src;
    TvGpuContext *s = ctx->priv;
    AVFilterLink *inlink = ctx->inputs[0];
    FilterLink *il = ff_filter_link(inlink);
    FilterLink *ol = ff_filter_link(outlink);
    AVRational sar = inlink->sample_aspect_ratio.num > 0 ? inlink->sample_aspect_ratio : (AVRational){ 1, 1 };
    double dar = (double)inlink->w * sar.num / ((double)inlink->h * sar.den);

    s->h = s->out_h & ~1;
    s->w = (dar > 1.5 ? s->out_w : s->h * 4 / 3) & ~7;      /* broadcast SD is either wide or 4:3 */
    outlink->w = s->display ? 64 : s->w;
    outlink->h = s->display ? 64 : s->h;
    outlink->sample_aspect_ratio = dar > 1.5 && !s->display ? av_make_q(s->h * 16, s->w * 9) : (AVRational){ 1, 1 };
    outlink->time_base.num = inlink->time_base.num;
    outlink->time_base.den = inlink->time_base.den * 2;
    ol->frame_rate.num = il->frame_rate.num * 2;
    ol->frame_rate.den = il->frame_rate.den;
    s->last_pts = AV_NOPTS_VALUE;
    return 0;
}

static av_cold int tvgpu_init(AVFilterContext *ctx)
{
    TvGpuContext *s = ctx->priv;
    s->to_helper = s->from_helper = -1;
    return 0;
}

static av_cold void tvgpu_uninit(AVFilterContext *ctx)
{
    TvGpuContext *s = ctx->priv;
    av_frame_free(&s->pending);
    if (s->to_helper >= 0)
        close(s->to_helper);                    /* the helper sees the end of its input and exits */
    if (s->from_helper >= 0)
        close(s->from_helper);
    if (s->pid > 0) {
        kill(s->pid, SIGTERM);
        waitpid(s->pid, NULL, 0);
    }
    if (s->shm)
        munmap(s->shm, s->shm_size);
    if (s->shm_path[0])
        unlink(s->shm_path);
}

static const enum AVPixelFormat tvgpu_pix_fmts[] = { AV_PIX_FMT_YUV420P, AV_PIX_FMT_YUVJ420P, AV_PIX_FMT_NONE };

static const AVFilterPad tvgpu_inputs[] = {
    {
        .name         = "default",
        .type         = AVMEDIA_TYPE_VIDEO,
        .filter_frame = tvgpu_filter_frame,
    },
};

static const AVFilterPad tvgpu_outputs[] = {
    {
        .name         = "default",
        .type         = AVMEDIA_TYPE_VIDEO,
        .config_props = tvgpu_config_output,
        .request_frame = tvgpu_request_frame,
    },
};

const AVFilter ff_vf_tvgpu = {
    .name        = "tvgpu",
    .description = NULL_IF_CONFIG_SMALL("Deinterlace and scale on the TV's graphics chip, through tvgpu-helper."),
    .priv_size   = sizeof(TvGpuContext),
    .priv_class  = &tvgpu_class,
    .init        = tvgpu_init,
    .uninit      = tvgpu_uninit,
    FILTER_INPUTS(tvgpu_inputs),
    FILTER_OUTPUTS(tvgpu_outputs),
    FILTER_PIXFMTS_ARRAY(tvgpu_pix_fmts),
};
