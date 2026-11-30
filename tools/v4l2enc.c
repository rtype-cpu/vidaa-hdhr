/* v4l2enc: tries the TV's hardware H.264 encoder (/dev/video2, mtk-vcodec-enc).
 *
 *   v4l2enc info [device]
 *       Read-only: what the encoder takes and gives, the picture sizes and rates it accepts, and its
 *       settings (bit rate, profile, ...).
 *   v4l2enc encode <width> <height> <fps> <frames> <bits a second> <out.h264> [device] [mmap|dmabuf]
 *       Encodes a moving test pattern and reports the speed. Nothing is shown on screen.
 *
 * Build: tools/tvcc -O2 -o build/tools/v4l2enc tools/v4l2enc.c
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/videodev2.h>

#ifndef V4L2_CTRL_FLAG_NEXT_COMPOUND
#define V4L2_CTRL_FLAG_NEXT_COMPOUND 0x40000000
#endif

static const char *fcc(unsigned f)
{
    static char s[4][8];
    static int n;
    char *p = s[n++ & 3];
    p[0] = f & 255; p[1] = (f >> 8) & 255; p[2] = (f >> 16) & 255; p[3] = (f >> 24) & 127; p[4] = 0;
    return p;
}

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

static int info(const char *dev)
{
    struct v4l2_capability cap;
    struct v4l2_query_ext_ctrl qc;
    unsigned types[2] = { V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE };
    int fd = open(dev, O_RDWR), t, i;
    if (fd < 0) {
        printf("cannot open %s: %s\n", dev, strerror(errno));
        return 1;
    }
    memset(&cap, 0, sizeof(cap));
    if (ioctl(fd, VIDIOC_QUERYCAP, &cap) == 0)
        printf("%s: driver %s, card %s, capabilities 0x%08x\n", dev, cap.driver, cap.card, cap.capabilities);
    for (t = 0; t < 2; t++) {
        printf("%s:\n", t ? "gives (encoded side)" : "takes (picture side)");
        for (i = 0;; i++) {
            struct v4l2_fmtdesc f;
            struct v4l2_frmsizeenum fs;
            memset(&f, 0, sizeof(f));
            f.index = i;
            f.type = types[t];
            if (ioctl(fd, VIDIOC_ENUM_FMT, &f) < 0)
                break;
            printf("  %s  %s", fcc(f.pixelformat), f.description);
            memset(&fs, 0, sizeof(fs));
            fs.pixel_format = f.pixelformat;
            if (ioctl(fd, VIDIOC_ENUM_FRAMESIZES, &fs) == 0) {
                if (fs.type == V4L2_FRMSIZE_TYPE_DISCRETE)
                    printf("  size %ux%u", fs.discrete.width, fs.discrete.height);
                else
                    printf("  sizes %ux%u to %ux%u, steps %u and %u", fs.stepwise.min_width, fs.stepwise.min_height,
                           fs.stepwise.max_width, fs.stepwise.max_height, fs.stepwise.step_width, fs.stepwise.step_height);
            }
            printf("\n");
        }
    }
    printf("settings:\n");
    memset(&qc, 0, sizeof(qc));
    qc.id = V4L2_CTRL_FLAG_NEXT_CTRL | V4L2_CTRL_FLAG_NEXT_COMPOUND;
    while (ioctl(fd, VIDIOC_QUERY_EXT_CTRL, &qc) == 0) {
        if (qc.type != V4L2_CTRL_TYPE_CTRL_CLASS) {
            struct v4l2_control c;
            c.id = qc.id;
            c.value = 0;
            if (ioctl(fd, VIDIOC_G_CTRL, &c) == 0)
                printf("  %-44s %lld to %lld, default %lld, now %d\n", qc.name, (long long)qc.minimum, (long long)qc.maximum,
                       (long long)qc.default_value, c.value);
            else
                printf("  %-44s %lld to %lld, default %lld\n", qc.name, (long long)qc.minimum, (long long)qc.maximum, (long long)qc.default_value);
        }
        qc.id |= V4L2_CTRL_FLAG_NEXT_CTRL | V4L2_CTRL_FLAG_NEXT_COMPOUND;
    }
    close(fd);
    return 0;
}

#define NBUF 3

/* One buffer from one of the TV's memory pools (/dev/dma_heap/<name>), as a dmabuf file descriptor. */
struct heap_request {
    unsigned long long len;
    unsigned fd, fd_flags;
    unsigned long long heap_flags;
};
#define HEAP_ALLOC _IOWR('H', 0x0, struct heap_request)

static int heap_alloc(const char *heap, unsigned len)
{
    char path[96];
    struct heap_request r;
    int h, ret;
    snprintf(path, sizeof(path), "/dev/dma_heap/%s", heap);
    h = open(path, O_RDWR);
    if (h < 0)
        return -1;
    memset(&r, 0, sizeof(r));
    r.len = (len + 4095) & ~4095u;
    r.fd_flags = O_RDWR | O_CLOEXEC;
    ret = ioctl(h, HEAP_ALLOC, &r);
    close(h);
    return ret < 0 ? -1 : (int)r.fd;
}

struct buf {
    void *start[3];
    unsigned length[3];
    int fd[3];
};

static int set_ctrl(int fd, unsigned id, int value, const char *name)
{
    struct v4l2_control c;
    c.id = id;
    c.value = value;
    if (ioctl(fd, VIDIOC_S_CTRL, &c) < 0) {
        printf("  setting %s to %d: refused (%s)\n", name, value, strerror(errno));
        return -1;
    }
    printf("  %s = %d\n", name, value);
    return 0;
}

static void pattern(struct buf *b, int w, int h, int stride, int n)
{
    unsigned char *y = b->start[0], *uv = b->start[1];
    int x, yy;
    for (yy = 0; yy < h; yy++)
        for (x = 0; x < w; x++)
            y[yy * stride + x] = (unsigned char)(((x + n * 4) >> 2) + (yy >> 1) + (((x / 64 + yy / 64 + n / 25) & 1) ? 60 : 0));
    for (yy = 0; yy < h / 2; yy++)
        for (x = 0; x < w; x += 2) {
            uv[yy * stride + x] = (unsigned char)(110 + ((yy + n) & 31));
            uv[yy * stride + x + 1] = (unsigned char)(140 - ((yy + n) & 31));
        }
}

static int encode(int w, int h, int fps, int frames, int bitrate, const char *out_path, const char *dev, const char *in_heap, const char *out_heap)
{
    struct v4l2_format fo, fc;
    struct v4l2_streamparm parm;
    struct v4l2_requestbuffers rb;
    struct buf ob[NBUF], cb[NBUF];
    int ob_free[NBUF], fd, i, p, sent = 0, got = 0, type, stride, nplanes;
    long long bytes = 0;
    double start, last_progress;
    FILE *out;

    fd = open(dev, O_RDWR | O_NONBLOCK);
    if (fd < 0) {
        printf("cannot open %s: %s\n", dev, strerror(errno));
        return 1;
    }
    out = fopen(out_path, "wb");
    if (!out) {
        printf("cannot write %s\n", out_path);
        return 1;
    }

    memset(&fc, 0, sizeof(fc));
    fc.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    fc.fmt.pix_mp.width = w;
    fc.fmt.pix_mp.height = h;
    fc.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_H264;
    fc.fmt.pix_mp.num_planes = 1;
    fc.fmt.pix_mp.plane_fmt[0].sizeimage = 2 * 1024 * 1024;
    if (ioctl(fd, VIDIOC_S_FMT, &fc) < 0) {
        printf("setting the encoded format failed: %s\n", strerror(errno));
        return 1;
    }
    memset(&fo, 0, sizeof(fo));
    fo.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    fo.fmt.pix_mp.width = w;
    fo.fmt.pix_mp.height = h;
    fo.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12M;     /* brightness plane, then U and V interleaved: the layout it lists sizes for */
    fo.fmt.pix_mp.num_planes = 2;
    if (ioctl(fd, VIDIOC_S_FMT, &fo) < 0) {
        printf("setting the picture format failed: %s\n", strerror(errno));
        return 1;
    }
    nplanes = fo.fmt.pix_mp.num_planes;
    stride = fo.fmt.pix_mp.plane_fmt[0].bytesperline ? (int)fo.fmt.pix_mp.plane_fmt[0].bytesperline : w;
    printf("picture side: %s %ux%u, %d planes, row length %d, plane sizes %u %u\n", fcc(fo.fmt.pix_mp.pixelformat),
           fo.fmt.pix_mp.width, fo.fmt.pix_mp.height, nplanes, stride, fo.fmt.pix_mp.plane_fmt[0].sizeimage,
           fo.fmt.pix_mp.plane_fmt[1].sizeimage);
    printf("encoded side: %s, buffer %u bytes\n", fcc(fc.fmt.pix_mp.pixelformat), fc.fmt.pix_mp.plane_fmt[0].sizeimage);
    if (nplanes != 2) {
        printf("the encoder changed the picture layout; this test only fills two planes\n");
        return 1;
    }

    memset(&parm, 0, sizeof(parm));
    parm.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    parm.parm.output.timeperframe.numerator = 1;
    parm.parm.output.timeperframe.denominator = fps;
    if (ioctl(fd, VIDIOC_S_PARM, &parm) < 0)
        printf("  setting the rate: refused (%s)\n", strerror(errno));
    set_ctrl(fd, V4L2_CID_MPEG_VIDEO_BITRATE, bitrate, "bit rate");
    set_ctrl(fd, V4L2_CID_MPEG_VIDEO_GOP_SIZE, fps / 2, "pictures between full pictures");
    set_ctrl(fd, V4L2_CID_MPEG_VIDEO_B_FRAMES, 0, "B pictures");
    set_ctrl(fd, V4L2_CID_MPEG_VIDEO_H264_PROFILE, V4L2_MPEG_VIDEO_H264_PROFILE_HIGH, "profile (4 = high)");
    set_ctrl(fd, V4L2_CID_MPEG_VIDEO_H264_LEVEL, V4L2_MPEG_VIDEO_H264_LEVEL_4_2, "level (13 = 4.2)");

    /* This driver takes neither its own (MMAP) buffers nor plain memory: the buffers have to come
     * from the TV's dedicated memory pools and be handed over as dmabuf file descriptors. */
    memset(&rb, 0, sizeof(rb));
    rb.count = NBUF;
    rb.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    rb.memory = V4L2_MEMORY_DMABUF;
    if (ioctl(fd, VIDIOC_REQBUFS, &rb) < 0 || rb.count < 1) {
        printf("asking for picture buffers failed: %s\n", strerror(errno));
        return 1;
    }
    for (i = 0; i < NBUF; i++) {
        for (p = 0; p < 2; p++) {
            unsigned len = fo.fmt.pix_mp.plane_fmt[p].sizeimage;
            ob[i].fd[p] = heap_alloc(in_heap, len);
            if (ob[i].fd[p] < 0) {
                printf("picture buffer %d plane %d: no memory from %s (%s)\n", i, p, in_heap, strerror(errno));
                return 1;
            }
            ob[i].length[p] = len;
            ob[i].start[p] = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, ob[i].fd[p], 0);
            if (ob[i].start[p] == MAP_FAILED) {
                printf("mapping picture buffer %d plane %d failed: %s\n", i, p, strerror(errno));
                return 1;
            }
        }
        ob_free[i] = 1;
    }
    memset(&rb, 0, sizeof(rb));
    rb.count = NBUF;
    rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    rb.memory = V4L2_MEMORY_DMABUF;
    if (ioctl(fd, VIDIOC_REQBUFS, &rb) < 0 || rb.count < 1) {
        printf("asking for encoded buffers failed: %s\n", strerror(errno));
        return 1;
    }
    for (i = 0; i < NBUF; i++) {
        struct v4l2_buffer b;
        struct v4l2_plane pl[1];
        unsigned len = fc.fmt.pix_mp.plane_fmt[0].sizeimage;
        cb[i].fd[0] = heap_alloc(out_heap, len);
        if (cb[i].fd[0] < 0) {
            printf("encoded buffer %d: no memory from %s (%s)\n", i, out_heap, strerror(errno));
            return 1;
        }
        cb[i].length[0] = len;
        cb[i].start[0] = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, cb[i].fd[0], 0);
        if (cb[i].start[0] == MAP_FAILED) {
            printf("mapping encoded buffer %d failed: %s\n", i, strerror(errno));
            return 1;
        }
        memset(&b, 0, sizeof(b));
        memset(pl, 0, sizeof(pl));
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        b.memory = V4L2_MEMORY_DMABUF;
        b.index = i;
        b.m.planes = pl;
        b.length = 1;
        pl[0].m.fd = cb[i].fd[0];
        pl[0].length = len;
        if (ioctl(fd, VIDIOC_QBUF, &b) < 0) {
            printf("queueing encoded buffer %d failed: %s\n", i, strerror(errno));
            return 1;
        }
    }
    type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    if (ioctl(fd, VIDIOC_STREAMON, &type) < 0) {
        printf("starting the picture side failed: %s\n", strerror(errno));
        return 1;
    }
    type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (ioctl(fd, VIDIOC_STREAMON, &type) < 0) {
        printf("starting the encoded side failed: %s\n", strerror(errno));
        return 1;
    }
    printf("started\n");

    start = last_progress = now_ms();
    while (got < frames) {
        struct pollfd pfd = { fd, POLLIN | POLLOUT | POLLERR, 0 };
        /* hand over a picture whenever a buffer is free */
        for (i = 0; i < NBUF && sent < frames; i++) {
            struct v4l2_buffer b;
            struct v4l2_plane pl[3];
            if (!ob_free[i])
                continue;
            pattern(&ob[i], w, h, stride, sent);
            memset(&b, 0, sizeof(b));
            memset(pl, 0, sizeof(pl));
            b.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
            b.memory = V4L2_MEMORY_DMABUF;
            b.index = i;
            b.m.planes = pl;
            b.length = 2;
            pl[0].bytesused = stride * h;
            pl[1].bytesused = stride * (h / 2);
            pl[0].m.fd = ob[i].fd[0];
            pl[0].length = ob[i].length[0];
            pl[1].m.fd = ob[i].fd[1];
            pl[1].length = ob[i].length[1];
            b.timestamp.tv_sec = sent / fps;
            b.timestamp.tv_usec = (sent % fps) * (1000000 / fps);
            if (ioctl(fd, VIDIOC_QBUF, &b) < 0) {
                printf("handing over picture %d failed: %s\n", sent, strerror(errno));
                goto done;
            }
            ob_free[i] = 0;
            sent++;
        }
        if (poll(&pfd, 1, 3000) <= 0) {
            printf("the encoder went quiet for 3 seconds (%d pictures in, %d out)\n", sent, got);
            break;
        }
        for (;;) {                                  /* used picture buffers come back */
            struct v4l2_buffer b;
            struct v4l2_plane pl[3];
            memset(&b, 0, sizeof(b));
            memset(pl, 0, sizeof(pl));
            b.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
            b.memory = V4L2_MEMORY_DMABUF;
            b.m.planes = pl;
            b.length = 2;
            if (ioctl(fd, VIDIOC_DQBUF, &b) < 0)
                break;
            ob_free[b.index] = 1;
        }
        for (;;) {                                  /* encoded pictures come out */
            struct v4l2_buffer b;
            struct v4l2_plane pl[1];
            memset(&b, 0, sizeof(b));
            memset(pl, 0, sizeof(pl));
            b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            b.memory = V4L2_MEMORY_DMABUF;
            b.m.planes = pl;
            b.length = 1;
            if (ioctl(fd, VIDIOC_DQBUF, &b) < 0)
                break;
            fwrite(cb[b.index].start[0], 1, pl[0].bytesused, out);
            bytes += pl[0].bytesused;
            got++;
            pl[0].m.fd = cb[b.index].fd[0];
            pl[0].length = cb[b.index].length[0];
            pl[0].bytesused = 0;
            if (ioctl(fd, VIDIOC_QBUF, &b) < 0) {
                printf("returning an encoded buffer failed: %s\n", strerror(errno));
                goto done;
            }
        }
        if (now_ms() - last_progress > 2000) {
            last_progress = now_ms();
            printf("  %d pictures in, %d out\n", sent, got);
        }
    }
done:
    {
        double ms = now_ms() - start;
        printf("%d pictures encoded in %.0f ms = %.1f a second; %lld bytes = %.1f Mbit/s at %d a second\n", got, ms,
               got * 1000.0 / ms, bytes, got ? bytes * 8.0 * fps / got / 1e6 : 0.0, fps);
    }
    type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    ioctl(fd, VIDIOC_STREAMOFF, &type);
    type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    ioctl(fd, VIDIOC_STREAMOFF, &type);
    fclose(out);
    close(fd);
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc >= 2 && !strcmp(argv[1], "info"))
        return info(argc > 2 ? argv[2] : "/dev/video2");
    if (argc >= 8 && !strcmp(argv[1], "encode"))
        return encode(atoi(argv[2]), atoi(argv[3]), atoi(argv[4]), atoi(argv[5]), atoi(argv[6]), argv[7], "/dev/video2", argc > 8 ? argv[8] : "mtk_venc_in_1", argc > 9 ? argv[9] : "mtk_venc_out_1");
    printf("usage: v4l2enc info [device]\n       v4l2enc encode <width> <height> <fps> <frames> <bits a second> <out.h264> [device]\n");
    return 2;
}
