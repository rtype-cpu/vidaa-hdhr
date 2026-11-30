/* Picture shape: reads from the video stream itself what shape its pictures are meant to be shown in.
 *
 * A 720x576 picture can be a wide (16:9) programme or an old 4:3 one; the size is the same and only the
 * stream says which, by stating the shape of a pixel. Shown the wrong way, people look wide and squat.
 * Feed 188-byte transport packets; the reader finds the service's video stream from the stream's own
 * tables and calls back when it first knows the shape and whenever it changes. It also reports, where
 * the stream carries them, the broadcaster's "active format" code (which part of the picture holds the
 * programme) and the frame rate the stream states.
 *
 * MPEG-2 and H.264 video. No memory is allocated. Not thread safe: one structure, one thread at a time.
 */
#ifndef LIVETV_SHAPE_H
#define LIVETV_SHAPE_H

#include <stddef.h>

struct shape_info {
    int codec;                  /* 2 = MPEG-2, 264 = H.264 */
    int width, height;          /* the coded picture, as the stream states it (H.264: before cropping is taken off) */
    int pixel_w, pixel_h;       /* the shape of one pixel as a ratio; 0 0 = not stated */
    int shape;                  /* the picture as a whole: 43 = 4:3, 169 = 16:9 or wider, 0 = not stated */
    int interlaced;             /* 1 = the stream may hold interlaced pictures, 0 = whole frames only, -1 = not known */
    int rate_num, rate_den;     /* frames a second as a ratio (25/1, 30000/1001 ...); 0 0 = not stated */
    int afd;                    /* active format code 0 to 15, -1 = none carried. 8 = the whole picture; 9 = a 4:3
                                 * programme in the middle; 10 = a 16:9 programme in the middle; 11 = 14:9;
                                 * 13 to 15 = as 9 to 11 with the edges meant to be cut on a narrower screen */
};

typedef void (*shape_callback)(void *user, const struct shape_info *info);

struct shape_section_buffer {
    unsigned char buf[1024 + 188];
    int len, need, on, cc;
};

typedef struct shape {
    unsigned program;           /* 0 = the first programme in the stream */
    unsigned pmt_pid, video_pid;
    int stream_type;            /* from the stream's tables: 2 = MPEG-2, 0x1B = H.264 */
    int fixed;
    shape_callback callback;
    void *user;
    struct shape_section_buffer pat, pmt;
    unsigned char head[2048];   /* the start of the video packet being collected: headers come first */
    int head_len, collecting, cc;
    struct shape_info now, sent;
    int have, sent_any;
    unsigned long packets, headers;
} shape_t;

void shape_init(shape_t *s, unsigned program, shape_callback callback, void *user);

/* Instead of letting it look in the stream's tables: the video stream's packet number and kind
 * (2 = MPEG-2, 264 = H.264). */
void shape_set_stream(shape_t *s, unsigned pid, int codec);

void shape_feed(shape_t *s, const unsigned char *packet);
void shape_feed_many(shape_t *s, const unsigned char *packets, size_t bytes);

/* Writes {"codec":..,"width":..,"height":..,"pixel":[w,h],"shape":43,"interlaced":1,"rate":[25,1],"afd":-1}.
 * Returns the length written, or -1 if `room` is too small. */
int shape_json(const struct shape_info *info, char *out, size_t room);

#endif
