/* Subtitles: reads teletext subtitles out of a DVB transport stream and hands them over as text.
 *
 * The channels this was written for (Australian DVB-T) carry their subtitles as teletext, page 801, not
 * as DVB picture subtitles. Feed 188-byte transport packets; the reader finds the service's teletext
 * stream and subtitle page from the stream's own tables, and calls back with each new subtitle: a few
 * runs of text, each with its row (1 to 23), starting column (0 to 39) and colour. A subtitle with no
 * runs means "clear the screen".
 *
 * An HDHomeRun's ordinary channel address (/auto/v<number>) does carry the teletext stream.
 *
 * No memory is allocated. Not thread safe: one structure, one thread at a time.
 */
#ifndef LIVETV_SUBS_H
#define LIVETV_SUBS_H

#include <stddef.h>

#define SUBS_MAX_RUNS 48
#define SUBS_TEXT 128           /* bytes of UTF-8 in a run, with the closing zero (40 characters at most) */

struct subs_run {
    unsigned char row;          /* 1 to 23; subtitles are usually on rows 18 to 22 */
    unsigned char col;          /* 0 to 39: the column of the first character */
    unsigned char colour;       /* 0 black, 1 red, 2 green, 3 yellow, 4 blue, 5 magenta, 6 cyan, 7 white */
    unsigned char tall;         /* 1 = double height: the run fills this row and the one below */
    char text[SUBS_TEXT];
};

struct subs_page {
    long long pts;              /* the stream's time stamp for it, in 1/90000 s; -1 if there was none */
    int runs;                   /* 0 = clear the subtitles */
    struct subs_run run[SUBS_MAX_RUNS];
};

typedef void (*subs_callback)(void *user, const struct subs_page *page);

struct subs_section_buffer {
    unsigned char buf[1024 + 188];
    int len, need, on, cc;
};

typedef struct subs {
    /* what to follow */
    unsigned program;           /* 0 = the first programme in the stream */
    unsigned pmt_pid, text_pid; /* 0 = not found yet */
    unsigned magazine, page;    /* magazine 1 to 8, page as two hexadecimal digits (801 = magazine 8, page 0x01) */
    int fixed;                  /* set by subs_set_stream: do not look in the tables */
    subs_callback callback;
    void *user;
    /* reading */
    struct subs_section_buffer pat, pmt;
    unsigned char pes[8192];
    int pes_len, pes_need, pes_on, pes_cc;
    long long pes_pts;
    /* the page being received */
    unsigned char cell[25][40];
    int receiving, option;
    long long page_pts;
    struct subs_page last;      /* what was last handed over, so that repeats are not sent again */
    int sent_any;
    /* counts, for checking */
    unsigned long lines, bad_lines, pages;
} subs_t;

/* program: the service's programme number, or 0 for the first one in the stream (an HDHomeRun channel
 * stream holds only one). */
void subs_init(subs_t *s, unsigned program, subs_callback callback, void *user);

/* Instead of letting it look in the stream's tables: the teletext stream's packet number, the magazine
 * (1 to 8) and the page (two hexadecimal digits). Page 801 is magazine 8, page 0x01. */
void subs_set_stream(subs_t *s, unsigned pid, unsigned magazine, unsigned page);

/* one 188-byte transport packet (starting with its 0x47) */
void subs_feed(subs_t *s, const unsigned char *packet);
void subs_feed_many(subs_t *s, const unsigned char *packets, size_t bytes);

/* Writes {"pts":N,"lines":[{"row":R,"col":C,"colour":K,"tall":0,"text":"..."}]}.
 * Returns the length written, or -1 if `room` is too small. */
int subs_json(const struct subs_page *page, char *out, size_t room);

#endif
