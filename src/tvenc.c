/*
 * h264_tvenc: H.264 encoding with the hardware encoder of MediaTek-based VIDAA televisions
 * (/dev/video2, driver mtk-vcodec-enc).
 *
 * FFmpeg's own V4L2 encoder (h264_v4l2m2m) does not work with this driver, for two reasons this file
 * deals with:
 *   - the driver takes neither its own (MMAP) buffers nor plain memory. Buffers have to come from the
 *     TV's dedicated memory pools, /dev/dma_heap/mtk_venc_in_1 for pictures and mtk_venc_out_1 for
 *     the encoded stream, and be handed over as dmabuf file descriptors;
 *   - it takes pictures only as NM12 (a brightness plane and a plane of interleaved U and V, as two
 *     separate buffers).
 *
 * Measured on a Hisense 100U7 (MT9655): 1920x1080 at about 76 pictures a second, where the software
 * MPEG-2 encoder manages about 55 on all four cores. One picture in gives one out (no B pictures), and
 * the stream settings (SPS, PPS) are repeated at every full picture, so a transport stream made from
 * the output can be joined part-way.
 *
 * Options: device, in_heap, out_heap. The usual -b:v, -g and frame rate apply.
 *
 * This file is offered under the same licence as FFmpeg (LGPL 2.1 or later).
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/videodev2.h>

#include "libavutil/common.h"
#include "libavutil/imgutils.h"
#include "libavutil/internal.h"
#include "libavutil/opt.h"
#include "libavutil/pixdesc.h"
#include "avcodec.h"
#include "codec_internal.h"
#include "encode.h"

#define TVENC_BUFS 3
#define TVENC_PTS 16

struct tvenc_heap_request {
    uint64_t len;
    uint32_t fd, fd_flags;
    uint64_t heap_flags;
};
#define TVENC_HEAP_ALLOC _IOWR('H', 0x0, struct tvenc_heap_request)

typedef struct TvEncBuffer {
    int fd[2];
    uint8_t *map[2];
    unsigned length[2];
    int free;
} TvEncBuffer;

typedef struct TvEncContext {
    const AVClass *class;
    char *device, *in_heap, *out_heap;      /* options */

    int fd, started;
    int stride, coded_h;
    TvEncBuffer in[TVENC_BUFS], out[TVENC_BUFS];
    int64_t pts[TVENC_PTS];                 /* times of pictures handed over and not yet returned, in order */
    int pts_head, pts_count;
} TvEncContext;

#define OFFSET(x) offsetof(TvEncContext, x)
#define FLAGS (AV_OPT_FLAG_VIDEO_PARAM | AV_OPT_FLAG_ENCODING_PARAM)
static const AVOption tvenc_options[] = {
    { "device",   "the encoder device",                  OFFSET(device),   AV_OPT_TYPE_STRING, { .str = "/dev/video2" },     0, 0, FLAGS },
    { "in_heap",  "memory pool for pictures",            OFFSET(in_heap),  AV_OPT_TYPE_STRING, { .str = "mtk_venc_in_1" },   0, 0, FLAGS },
    { "out_heap", "memory pool for the encoded stream",  OFFSET(out_heap), AV_OPT_TYPE_STRING, { .str = "mtk_venc_out_1" },  0, 0, FLAGS },
    { NULL }
};

static const AVClass tvenc_class = {
    .class_name = "h264_tvenc",
    .item_name  = av_default_item_name,
    .option     = tvenc_options,
    .version    = LIBAVUTIL_VERSION_INT,
};

static int tvenc_heap_alloc(const char *heap, unsigned len)
{
    char path[96];
    struct tvenc_heap_request r = { 0 };
    int h, ret;
    snprintf(path, sizeof(path), "/dev/dma_heap/%s", heap);
    h = open(path, O_RDWR);
    if (h < 0)
        return -1;
    r.len = (len + 4095) & ~4095u;
    r.fd_flags = O_RDWR | O_CLOEXEC;
    ret = ioctl(h, TVENC_HEAP_ALLOC, &r);
    close(h);
    return ret < 0 ? -1 : (int)r.fd;
}

static void tvenc_ctrl(AVCodecContext *avctx, unsigned id, int value, const char *name)
{
    TvEncContext *s = avctx->priv_data;
    struct v4l2_control c = { .id = id, .value = value };
    if (ioctl(s->fd, VIDIOC_S_CTRL, &c) < 0)
        av_log(avctx, AV_LOG_WARNING, "the encoder refused %s = %d\n", name, value);
}

static av_cold int tvenc_close(AVCodecContext *avctx)
{
    TvEncContext *s = avctx->priv_data;
    int i, p, type;
    if (s->fd >= 0 && s->started) {
        type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        ioctl(s->fd, VIDIOC_STREAMOFF, &type);
        type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        ioctl(s->fd, VIDIOC_STREAMOFF, &type);
    }
    for (i = 0; i < TVENC_BUFS; i++) {
        for (p = 0; p < 2; p++) {
            if (s->in[i].map[p])
                munmap(s->in[i].map[p], s->in[i].length[p]);
            if (s->in[i].fd[p] > 0)
                close(s->in[i].fd[p]);
        }
        if (s->out[i].map[0])
            munmap(s->out[i].map[0], s->out[i].length[0]);
        if (s->out[i].fd[0] > 0)
            close(s->out[i].fd[0]);
    }
    if (s->fd >= 0)
        close(s->fd);
    s->fd = -1;
    return 0;
}

static av_cold int tvenc_init(AVCodecContext *avctx)
{
    TvEncContext *s = avctx->priv_data;
    struct v4l2_format fc = { 0 }, fo = { 0 };
    struct v4l2_streamparm parm = { 0 };
    struct v4l2_requestbuffers rb = { 0 };
    AVRational rate = avctx->framerate.num > 0 ? avctx->framerate : av_inv_q(avctx->time_base);
    int i, p, type;

    s->fd = open(s->device, O_RDWR | O_NONBLOCK);
    if (s->fd < 0) {
        av_log(avctx, AV_LOG_ERROR, "cannot open %s: %s\n", s->device, strerror(errno));
        return AVERROR(errno);
    }
    fc.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    fc.fmt.pix_mp.width = avctx->width;
    fc.fmt.pix_mp.height = avctx->height;
    fc.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_H264;
    fc.fmt.pix_mp.num_planes = 1;
    fc.fmt.pix_mp.plane_fmt[0].sizeimage = 2 * 1024 * 1024;
    fo.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    fo.fmt.pix_mp.width = avctx->width;
    fo.fmt.pix_mp.height = avctx->height;
    fo.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12M;
    fo.fmt.pix_mp.num_planes = 2;
    if (ioctl(s->fd, VIDIOC_S_FMT, &fc) < 0 || ioctl(s->fd, VIDIOC_S_FMT, &fo) < 0 || fo.fmt.pix_mp.num_planes != 2) {
        av_log(avctx, AV_LOG_ERROR, "the encoder does not accept %dx%d (it takes 160x128 to 1920x1088)\n", avctx->width, avctx->height);
        return AVERROR(EINVAL);
    }
    s->stride = fo.fmt.pix_mp.plane_fmt[0].bytesperline ? fo.fmt.pix_mp.plane_fmt[0].bytesperline : avctx->width;
    s->coded_h = fo.fmt.pix_mp.height;

    parm.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    parm.parm.output.timeperframe.numerator = rate.den > 0 ? rate.den : 1;
    parm.parm.output.timeperframe.denominator = rate.num > 0 ? rate.num : 50;
    ioctl(s->fd, VIDIOC_S_PARM, &parm);
    tvenc_ctrl(avctx, V4L2_CID_MPEG_VIDEO_BITRATE, avctx->bit_rate > 0 ? (int)avctx->bit_rate : 12000000, "bit rate");
    tvenc_ctrl(avctx, V4L2_CID_MPEG_VIDEO_GOP_SIZE, avctx->gop_size > 0 ? avctx->gop_size : 25, "pictures between full pictures");
    tvenc_ctrl(avctx, V4L2_CID_MPEG_VIDEO_H264_PROFILE, V4L2_MPEG_VIDEO_H264_PROFILE_HIGH, "profile");
    tvenc_ctrl(avctx, V4L2_CID_MPEG_VIDEO_H264_LEVEL, V4L2_MPEG_VIDEO_H264_LEVEL_4_2, "level");

    rb.count = TVENC_BUFS;
    rb.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    rb.memory = V4L2_MEMORY_DMABUF;
    if (ioctl(s->fd, VIDIOC_REQBUFS, &rb) < 0) {
        av_log(avctx, AV_LOG_ERROR, "the encoder refused picture buffers: %s\n", strerror(errno));
        return AVERROR(errno);
    }
    for (i = 0; i < TVENC_BUFS; i++) {
        for (p = 0; p < 2; p++) {
            unsigned len = fo.fmt.pix_mp.plane_fmt[p].sizeimage;
            s->in[i].fd[p] = tvenc_heap_alloc(s->in_heap, len);
            if (s->in[i].fd[p] < 0) {
                av_log(avctx, AV_LOG_ERROR, "no memory from the pool %s (is another encoder running?)\n", s->in_heap);
                return AVERROR(ENOMEM);
            }
            s->in[i].length[p] = len;
            s->in[i].map[p] = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, s->in[i].fd[p], 0);
            if (s->in[i].map[p] == MAP_FAILED) {
                s->in[i].map[p] = NULL;
                return AVERROR(ENOMEM);
            }
        }
        s->in[i].free = 1;
    }
    memset(&rb, 0, sizeof(rb));
    rb.count = TVENC_BUFS;
    rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    rb.memory = V4L2_MEMORY_DMABUF;
    if (ioctl(s->fd, VIDIOC_REQBUFS, &rb) < 0) {
        av_log(avctx, AV_LOG_ERROR, "the encoder refused stream buffers: %s\n", strerror(errno));
        return AVERROR(errno);
    }
    for (i = 0; i < TVENC_BUFS; i++) {
        struct v4l2_buffer b = { 0 };
        struct v4l2_plane pl[1] = { { 0 } };
        unsigned len = fc.fmt.pix_mp.plane_fmt[0].sizeimage;
        s->out[i].fd[0] = tvenc_heap_alloc(s->out_heap, len);
        if (s->out[i].fd[0] < 0) {
            av_log(avctx, AV_LOG_ERROR, "no memory from the pool %s (is another encoder running?)\n", s->out_heap);
            return AVERROR(ENOMEM);
        }
        s->out[i].length[0] = len;
        s->out[i].map[0] = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, s->out[i].fd[0], 0);
        if (s->out[i].map[0] == MAP_FAILED) {
            s->out[i].map[0] = NULL;
            return AVERROR(ENOMEM);
        }
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        b.memory = V4L2_MEMORY_DMABUF;
        b.index = i;
        b.m.planes = pl;
        b.length = 1;
        pl[0].m.fd = s->out[i].fd[0];
        pl[0].length = len;
        if (ioctl(s->fd, VIDIOC_QBUF, &b) < 0)
            return AVERROR(errno);
    }
    type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    if (ioctl(s->fd, VIDIOC_STREAMON, &type) < 0)
        return AVERROR(errno);
    type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (ioctl(s->fd, VIDIOC_STREAMON, &type) < 0)
        return AVERROR(errno);
    s->started = 1;
    av_log(avctx, AV_LOG_INFO, "hardware H.264 encoder: %dx%d (coded %dx%d), %d kbit/s\n", avctx->width, avctx->height,
           s->stride, s->coded_h, (int)((avctx->bit_rate > 0 ? avctx->bit_rate : 12000000) / 1000));
    return 0;
}

/* picture buffers the encoder has finished with come back */
static void tvenc_collect(TvEncContext *s)
{
    for (;;) {
        struct v4l2_buffer b = { 0 };
        struct v4l2_plane pl[2] = { { 0 } };
        b.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        b.memory = V4L2_MEMORY_DMABUF;
        b.m.planes = pl;
        b.length = 2;
        if (ioctl(s->fd, VIDIOC_DQBUF, &b) < 0)
            return;
        if (b.index < TVENC_BUFS)
            s->in[b.index].free = 1;
    }
}

static int tvenc_wait(TvEncContext *s, int events)
{
    struct pollfd pfd = { s->fd, events | POLLERR, 0 };
    return poll(&pfd, 1, 2000) > 0 ? 0 : AVERROR(ETIMEDOUT);
}

/* does this piece of stream hold a picture, or only settings? */
static int tvenc_has_picture(const uint8_t *d, int n, int *key)
{
    int i, found = 0;
    for (i = 0; i + 3 < n; i++)
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
            int t = d[i + 3] & 31;
            if (t == 5)
                *key = found = 1;
            else if (t == 1)
                found = 1;
            if (found)
                break;
            i += 3;
        }
    return found;
}

static int tvenc_encode(AVCodecContext *avctx, AVPacket *pkt, const AVFrame *frame, int *got_packet)
{
    TvEncContext *s = avctx->priv_data;
    struct v4l2_buffer b = { 0 };
    struct v4l2_plane pl[2] = { { 0 } };
    int i, y, ret, w = avctx->width, h = avctx->height, tries;

    if (!frame)
        return 0;

    /* a free picture buffer */
    for (tries = 0;; tries++) {
        tvenc_collect(s);
        for (i = 0; i < TVENC_BUFS && !s->in[i].free; i++)
            ;
        if (i < TVENC_BUFS)
            break;
        if (tries > 3 || (ret = tvenc_wait(s, POLLOUT)) < 0) {
            av_log(avctx, AV_LOG_ERROR, "the encoder is not taking pictures\n");
            return AVERROR(EIO);
        }
    }
    /* copy the picture in: brightness as it is, and U and V interleaved. Rows below the picture (the
     * encoder works in whole blocks of 16) repeat the last row, so nothing stray is encoded there. */
    {
        uint8_t *dy = s->in[i].map[0], *duv = s->in[i].map[1];
        av_image_copy_plane(dy, s->stride, frame->data[0], frame->linesize[0], w, h);
        for (y = h; y < s->coded_h; y++)
            memcpy(dy + (size_t)y * s->stride, dy + (size_t)(h - 1) * s->stride, w);
        if (frame->format == AV_PIX_FMT_NV12) {
            av_image_copy_plane(duv, s->stride, frame->data[1], frame->linesize[1], w, h / 2);
        } else {
            for (y = 0; y < h / 2; y++) {
                const uint8_t *su = frame->data[1] + (size_t)y * frame->linesize[1];
                const uint8_t *sv = frame->data[2] + (size_t)y * frame->linesize[2];
                uint8_t *d = duv + (size_t)y * s->stride;
                int x;
                for (x = 0; x < w / 2; x++) {
                    d[2 * x] = su[x];
                    d[2 * x + 1] = sv[x];
                }
            }
        }
        for (y = h / 2; y < s->coded_h / 2; y++)
            memcpy(duv + (size_t)y * s->stride, duv + (size_t)(h / 2 - 1) * s->stride, w);
    }
    b.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    b.memory = V4L2_MEMORY_DMABUF;
    b.index = i;
    b.m.planes = pl;
    b.length = 2;
    pl[0].m.fd = s->in[i].fd[0];
    pl[0].length = s->in[i].length[0];
    pl[0].bytesused = s->stride * s->coded_h;
    pl[1].m.fd = s->in[i].fd[1];
    pl[1].length = s->in[i].length[1];
    pl[1].bytesused = s->stride * (s->coded_h / 2);
    if (ioctl(s->fd, VIDIOC_QBUF, &b) < 0) {
        av_log(avctx, AV_LOG_ERROR, "handing a picture to the encoder failed: %s\n", strerror(errno));
        return AVERROR(errno);
    }
    s->in[i].free = 0;
    if (s->pts_count < TVENC_PTS) {
        s->pts[(s->pts_head + s->pts_count) % TVENC_PTS] = frame->pts;
        s->pts_count++;
    }

    /* its encoded form: one picture in, one out. A piece holding only the stream settings is skipped
     * (the settings are repeated with every full picture). */
    for (tries = 0; tries < 4; tries++) {
        struct v4l2_buffer ob = { 0 };
        struct v4l2_plane opl[1] = { { 0 } };
        int key = 0, size;
        ob.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        ob.memory = V4L2_MEMORY_DMABUF;
        ob.m.planes = opl;
        ob.length = 1;
        if (ioctl(s->fd, VIDIOC_DQBUF, &ob) < 0) {
            if (errno != EAGAIN)
                return AVERROR(errno);
            if ((ret = tvenc_wait(s, POLLIN)) < 0) {
                av_log(avctx, AV_LOG_ERROR, "the encoder went quiet\n");
                return ret;
            }
            tries--;
            continue;
        }
        size = opl[0].bytesused;
        if (ob.index < TVENC_BUFS && tvenc_has_picture(s->out[ob.index].map[0], size, &key)) {
            if ((ret = ff_get_encode_buffer(avctx, pkt, size, 0)) < 0)
                return ret;
            memcpy(pkt->data, s->out[ob.index].map[0], size);
            if (key || (ob.flags & V4L2_BUF_FLAG_KEYFRAME))
                pkt->flags |= AV_PKT_FLAG_KEY;
            if (s->pts_count > 0) {
                pkt->pts = pkt->dts = s->pts[s->pts_head];
                s->pts_head = (s->pts_head + 1) % TVENC_PTS;
                s->pts_count--;
            }
            *got_packet = 1;
        }
        opl[0].m.fd = s->out[ob.index].fd[0];
        opl[0].length = s->out[ob.index].length[0];
        opl[0].bytesused = 0;
        if (ioctl(s->fd, VIDIOC_QBUF, &ob) < 0)
            return AVERROR(errno);
        if (*got_packet)
            return 0;
    }
    return 0;
}

const FFCodec ff_h264_tvenc_encoder = {
    .p.name         = "h264_tvenc",
    CODEC_LONG_NAME("H.264 with the hardware encoder of MediaTek VIDAA televisions"),
    .p.type         = AVMEDIA_TYPE_VIDEO,
    .p.id           = AV_CODEC_ID_H264,
    .p.capabilities = AV_CODEC_CAP_DR1 | AV_CODEC_CAP_HARDWARE,
    .p.priv_class   = &tvenc_class,
    .priv_data_size = sizeof(TvEncContext),
    .init           = tvenc_init,
    FF_CODEC_ENCODE_CB(tvenc_encode),
    .close          = tvenc_close,
    .p.pix_fmts     = (const enum AVPixelFormat[]) { AV_PIX_FMT_YUV420P, AV_PIX_FMT_NV12, AV_PIX_FMT_NONE },
    .caps_internal  = FF_CODEC_CAP_INIT_CLEANUP,
};
