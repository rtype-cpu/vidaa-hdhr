/* Closed captions: reads North American "line 21" captions (CEA-608) out of a transport stream's video
 * and hands them over as text.
 *
 * Where 60-a-second broadcasts have subtitles at all they are these: caption bytes carried inside the
 * video stream itself, two bytes for each field, in user data marked "GA94" (ATSC A/53). Feed 188-byte
 * transport packets; the reader finds the service's video stream from the stream's own tables and calls
 * back whenever the caption on screen changes: runs of text, each with its row (1 to 15), its starting
 * column (0 to 31) and its style. A caption with no runs means "clear the screen".
 *
 * Only the first caption channel (CC1, the programme's own language) is read. MPEG-2 and H.264 video.
 * No memory is allocated. Not thread safe: one structure, one thread at a time.
 */
#ifndef LIVETV_CC608_H
#define LIVETV_CC608_H

#include <stddef.h>

#define CC608_ROWS 15
#define CC608_COLS 32
#define CC608_MAX_RUNS 32
#define CC608_TEXT 100          /* bytes of UTF-8 in a run, with the closing zero (32 characters at most) */

struct cc608_run {
    unsigned char row;          /* 1 to 15 from the top; captions are usually on the last few */
    unsigned char col;          /* 0 to 31: the column of the first character */
    unsigned char colour;       /* 0 white, 1 green, 2 blue, 3 cyan, 4 red, 5 yellow, 6 magenta */
    unsigned char italic, underline;
    char text[CC608_TEXT];
};

struct cc608_page {
    long long pts;              /* the stream's time stamp of the picture it came with, in 1/90000 s; -1 = none */
    int runs;                   /* 0 = clear the captions */
    struct cc608_run run[CC608_MAX_RUNS];
};

typedef void (*cc608_callback)(void *user, const struct cc608_page *page);

struct cc608_section_buffer {
    unsigned char buf[1024 + 188];
    int len, need, on, cc;
};

struct cc608_cell { unsigned short ch; unsigned char style; };      /* style: colour in bits 0-2, italic 8, underline 16 */

typedef struct cc608 {
    unsigned program, pmt_pid, video_pid;
    int stream_type, fixed;
    cc608_callback callback;
    void *user;
    struct cc608_section_buffer pat, pmt;
    /* the start of the video packet being collected */
    unsigned char head[4096];
    int head_len, collecting, cc;
    long long pes_pts;
    /* caption bytes held back for a picture that is shown later than it is sent */
    unsigned char held[96];
    int held_len;
    long long held_pts;
    /* the caption decoder */
    struct cc608_cell shown[CC608_ROWS][CC608_COLS], hidden[CC608_ROWS][CC608_COLS];
    int mode;                   /* 0 none yet, 1 pop-on, 2 roll-up, 3 paint-on, 4 text (ignored) */
    int rollup, row, col, style;
    int channel;                /* which caption channel the bytes now arriving belong to: 1 or 2 */
    int last_c1, last_c2;       /* the last control pair, to drop its repeat */
    int dirty;
    struct cc608_page last;
    int sent_any;
    unsigned long pairs, pictures;
} cc608_t;

void cc608_init(cc608_t *s, unsigned program, cc608_callback callback, void *user);
void cc608_set_stream(cc608_t *s, unsigned pid, int codec);      /* codec: 2 = MPEG-2, 264 = H.264 */
void cc608_feed(cc608_t *s, const unsigned char *packet);
void cc608_feed_many(cc608_t *s, const unsigned char *packets, size_t bytes);

/* Writes {"pts":N,"lines":[{"row":R,"col":C,"colour":K,"italic":0,"underline":0,"text":"..."}]}.
 * Returns the length written, or -1 if `room` is too small. */
int cc608_json(const struct cc608_page *page, char *out, size_t room);

#endif
