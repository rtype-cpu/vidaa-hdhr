/* North American closed captions (CEA-608) from the video stream. See cc608.h.
 *
 * Standards followed: ISO/IEC 13818-1 (tables, PES packets); ATSC A/53 part 4 (caption bytes in MPEG-2
 * user data marked "GA94", type 3) and ATSC A/72 / SCTE 128 (the same in H.264 extra information);
 * CEA-608 (what the byte pairs mean: characters, where they go, pop-on, roll-up and paint-on captions).
 *
 * The caption bytes travel with the pictures, and pictures are sent in a different order from the one
 * they are shown in. Bytes that came with a picture shown later are held until the pictures before it
 * have gone by; without that, words arrive out of order.
 *
 * Not handled: the second caption channel and the text channels; the newer CEA-708 captions carried
 * beside these (every broadcast that has them must carry the 608 form too); flashing.
 */
#include "cc608.h"

#include <stdio.h>
#include <string.h>

/* ---- the CRC the stream's tables end with ---- */
static unsigned long crc_table[256];
static int crc_ready;

static unsigned long section_crc(const unsigned char *p, int n)
{
    unsigned long c = 0xFFFFFFFFul;
    int i, k;
    if (!crc_ready) {
        for (i = 0; i < 256; i++) {
            unsigned long v = (unsigned long)i << 24;
            for (k = 0; k < 8; k++)
                v = (v & 0x80000000ul) ? ((v << 1) ^ 0x04C11DB7ul) : (v << 1);
            crc_table[i] = v & 0xFFFFFFFFul;
        }
        crc_ready = 1;
    }
    while (n--)
        c = ((c << 8) ^ crc_table[((c >> 24) ^ *p++) & 255]) & 0xFFFFFFFFul;
    return c;
}

/* ---- the caption decoder ---- */

/* the ordinary characters are ASCII except these */
static unsigned basic_char(unsigned c)
{
    switch (c) {
        case 0x2A: return 0x00E1;   /* a acute */
        case 0x5C: return 0x00E9;   /* e acute */
        case 0x5E: return 0x00ED;   /* i acute */
        case 0x5F: return 0x00F3;   /* o acute */
        case 0x60: return 0x00FA;   /* u acute */
        case 0x7B: return 0x00E7;   /* c cedilla */
        case 0x7C: return 0x00F7;   /* division sign */
        case 0x7D: return 0x00D1;   /* N tilde */
        case 0x7E: return 0x00F1;   /* n tilde */
        case 0x7F: return 0x2588;   /* solid block */
    }
    return c;
}

static const unsigned short special_char[16] = {    /* 0x11 0x30 to 0x3F */
    0x00AE, 0x00B0, 0x00BD, 0x00BF, 0x2122, 0x00A2, 0x00A3, 0x266A, 0x00E0, 0x0020, 0x00E8, 0x00E2, 0x00EA, 0x00EE, 0x00F4, 0x00FB
};
static const unsigned short extended_a[32] = {      /* 0x12 0x20 to 0x3F: Spanish, French and others */
    0x00C1, 0x00C9, 0x00D3, 0x00DA, 0x00DC, 0x00FC, 0x2018, 0x00A1, 0x002A, 0x0027, 0x2014, 0x00A9, 0x2120, 0x2022, 0x201C, 0x201D,
    0x00C0, 0x00C2, 0x00C7, 0x00C8, 0x00CA, 0x00CB, 0x00EB, 0x00CE, 0x00CF, 0x00EF, 0x00D4, 0x00D9, 0x00F9, 0x00DB, 0x00AB, 0x00BB
};
static const unsigned short extended_b[32] = {      /* 0x13 0x20 to 0x3F: Portuguese, German, Danish */
    0x00C3, 0x00E3, 0x00CD, 0x00CC, 0x00EC, 0x00D2, 0x00F2, 0x00D5, 0x00F5, 0x007B, 0x007D, 0x005C, 0x005E, 0x005F, 0x007C, 0x007E,
    0x00C4, 0x00E4, 0x00D6, 0x00F6, 0x00DF, 0x00A5, 0x00A4, 0x2502, 0x00C5, 0x00E5, 0x00D8, 0x00F8, 0x250C, 0x2510, 0x2514, 0x2518
};

static struct cc608_cell (*target(cc608_t *s))[CC608_COLS]
{
    return s->mode == 1 ? s->hidden : s->shown;      /* pop-on captions are built out of sight */
}

static void put_char(cc608_t *s, unsigned ch)
{
    struct cc608_cell (*m)[CC608_COLS] = target(s);
    if (s->mode == 0 || s->mode == 4)
        return;
    if (s->col > CC608_COLS - 1)
        s->col = CC608_COLS - 1;
    m[s->row][s->col].ch = (unsigned short)ch;
    m[s->row][s->col].style = (unsigned char)s->style;
    if (s->col < CC608_COLS - 1)
        s->col++;
    if (s->mode != 1)
        s->dirty = 1;
}

static void roll(cc608_t *s)                         /* the roll-up window moves up a line */
{
    int top = s->row - s->rollup + 1, r;
    if (top < 0)
        top = 0;
    for (r = top; r < s->row; r++)
        memcpy(s->shown[r], s->shown[r + 1], sizeof(s->shown[0]));
    memset(s->shown[s->row], 0, sizeof(s->shown[0]));
    for (r = 0; r < top; r++)
        memset(s->shown[r], 0, sizeof(s->shown[0]));
    s->col = 0;
    s->dirty = 1;
}

static void control(cc608_t *s, int c1, int c2)
{
    static const int pac_row[16] = { 10, 0, 0, 1, 2, 3, 11, 12, 13, 14, 4, 5, 6, 7, 8, 9 };
    c1 &= 0x17;                                      /* the two caption channels differ in one bit: taken off */
    if (c2 >= 0x40) {                                /* where the next characters go, and how they look */
        int row = pac_row[((c1 & 7) << 1) | ((c2 >> 5) & 1)];
        if (c1 == 0x10 && (c2 & 0x20))
            return;
        if (s->mode == 2 && row != s->row) {         /* a roll-up caption moved: take its lines along */
            int n = s->rollup, k;
            struct cc608_cell keep[4][CC608_COLS];
            for (k = 0; k < n; k++)
                if (s->row - k >= 0)
                    memcpy(keep[k], s->shown[s->row - k], sizeof(keep[0]));
                else
                    memset(keep[k], 0, sizeof(keep[0]));
            memset(s->shown, 0, sizeof(s->shown));
            for (k = 0; k < n; k++)
                if (row - k >= 0)
                    memcpy(s->shown[row - k], keep[k], sizeof(keep[0]));
            s->dirty = 1;
        }
        s->row = row;
        s->style = 0;
        if (c2 & 0x10)
            s->col = ((c2 >> 1) & 7) * 4;            /* indent, white */
        else {
            int k = (c2 >> 1) & 7;
            s->col = 0;
            if (k == 7)
                s->style = 8;                        /* italic white */
            else
                s->style = k;
        }
        if (c2 & 1)
            s->style |= 16;
        return;
    }
    if (c1 == 0x11 && c2 >= 0x20 && c2 <= 0x2F) {    /* a change of colour or italics in the middle of a row: takes a space */
        int k = (c2 >> 1) & 7;
        put_char(s, ' ');
        s->style = k == 7 ? ((s->style & 7) | 8) : k;
        if (c2 & 1)
            s->style |= 16;
        return;
    }
    if (c1 == 0x11 && c2 >= 0x30 && c2 <= 0x3F) {
        put_char(s, special_char[c2 - 0x30]);
        return;
    }
    if ((c1 == 0x12 || c1 == 0x13) && c2 >= 0x20 && c2 <= 0x3F) {    /* an accented letter: it replaces the plain one sent before it */
        if (s->col > 0 && s->mode != 0 && s->mode != 4)
            s->col--;
        put_char(s, c1 == 0x12 ? extended_a[c2 - 0x20] : extended_b[c2 - 0x20]);
        return;
    }
    if (c1 == 0x17 && c2 >= 0x21 && c2 <= 0x23) {    /* move right by one to three columns */
        s->col += c2 - 0x20;
        if (s->col > CC608_COLS - 1)
            s->col = CC608_COLS - 1;
        return;
    }
    if (c1 != 0x14 && c1 != 0x15)
        return;
    switch (c2) {
        case 0x20:                                   /* a pop-on caption begins: built out of sight */
            s->mode = 1;
            break;
        case 0x21:                                   /* backspace */
            if (s->col > 0 && s->mode != 0 && s->mode != 4) {
                s->col--;
                target(s)[s->row][s->col].ch = 0;
                if (s->mode != 1)
                    s->dirty = 1;
            }
            break;
        case 0x24: {                                 /* delete to the end of the row */
            int k;
            if (s->mode == 0 || s->mode == 4)
                break;
            for (k = s->col; k < CC608_COLS; k++)
                target(s)[s->row][k].ch = 0;
            if (s->mode != 1)
                s->dirty = 1;
            break;
        }
        case 0x25: case 0x26: case 0x27:             /* roll-up captions of two, three or four rows */
            if (s->mode != 2) {
                memset(s->shown, 0, sizeof(s->shown));
                memset(s->hidden, 0, sizeof(s->hidden));
                s->row = CC608_ROWS - 1;
                s->col = 0;
                s->dirty = 1;
            }
            s->mode = 2;
            s->rollup = c2 - 0x23;
            break;
        case 0x29:                                   /* paint-on: straight onto the screen */
            s->mode = 3;
            break;
        case 0x2A: case 0x2B:                        /* the text channels: not captions */
            s->mode = 4;
            break;
        case 0x2C:                                   /* clear the screen */
            memset(s->shown, 0, sizeof(s->shown));
            s->dirty = 1;
            break;
        case 0x2D:                                   /* new line (roll-up) */
            if (s->mode == 2)
                roll(s);
            break;
        case 0x2E:                                   /* clear what is being built out of sight */
            memset(s->hidden, 0, sizeof(s->hidden));
            break;
        case 0x2F:                                   /* show what was built: the two swap */
            {
                struct cc608_cell t[CC608_ROWS][CC608_COLS];
                memcpy(t, s->shown, sizeof(t));
                memcpy(s->shown, s->hidden, sizeof(t));
                memcpy(s->hidden, t, sizeof(t));
                s->mode = 1;
                s->dirty = 1;
            }
            break;
    }
}

static int odd_parity(unsigned v)
{
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return (int)(v & 1);
}

/* one pair of caption bytes from the first field */
static void pair(cc608_t *s, unsigned b1, unsigned b2)
{
    int c1, c2;
    if (!odd_parity(b1) || !odd_parity(b2))          /* damaged in reception: dropped */
        return;
    c1 = (int)(b1 & 0x7F);
    c2 = (int)(b2 & 0x7F);
    if (!c1 && !c2)
        return;
    s->pairs++;
    if (c1 >= 0x10 && c1 <= 0x1F) {                  /* a control pair; each is sent twice */
        if (c1 == s->last_c1 && c2 == s->last_c2) {
            s->last_c1 = s->last_c2 = 0;
            return;
        }
        s->last_c1 = c1;
        s->last_c2 = c2;
        s->channel = (c1 & 8) ? 2 : 1;
        if (s->channel == 1)
            control(s, c1, c2);
        return;
    }
    s->last_c1 = s->last_c2 = 0;
    if (s->channel != 1)
        return;
    if (c1 >= 0x20)
        put_char(s, basic_char((unsigned)c1));
    if (c2 >= 0x20)
        put_char(s, basic_char((unsigned)c2));
}

static int put_utf8(char *out, int at, int room, unsigned c)
{
    if (c < 0x80) {
        if (at + 1 >= room) return at;
        out[at++] = (char)c;
    } else if (c < 0x800) {
        if (at + 2 >= room) return at;
        out[at++] = (char)(0xC0 | (c >> 6));
        out[at++] = (char)(0x80 | (c & 63));
    } else {
        if (at + 3 >= room) return at;
        out[at++] = (char)(0xE0 | (c >> 12));
        out[at++] = (char)(0x80 | ((c >> 6) & 63));
        out[at++] = (char)(0x80 | (c & 63));
    }
    return at;
}

/* what is on the screen now, as runs of text; handed over if it differs from the last */
static void report(cc608_t *s, long long pts)
{
    struct cc608_page pg;
    int r, c;
    s->dirty = 0;
    memset(&pg, 0, sizeof(pg));
    pg.pts = pts;
    for (r = 0; r < CC608_ROWS; r++) {
        struct cc608_run run;
        int len = 0;
        memset(&run, 0, sizeof(run));
        for (c = 0; c <= CC608_COLS; c++) {
            unsigned ch = c < CC608_COLS ? s->shown[r][c].ch : 0;
            int style = c < CC608_COLS ? s->shown[r][c].style : 0;
            if (len && (!ch || style != (run.colour | (run.italic ? 8 : 0) | (run.underline ? 16 : 0)))) {
                while (len > 0 && run.text[len - 1] == ' ')
                    len--;
                run.text[len] = 0;
                if (len && pg.runs < CC608_MAX_RUNS)
                    pg.run[pg.runs++] = run;
                len = 0;
            }
            if (!ch)
                continue;
            if (!len) {
                if (ch == ' ')
                    continue;
                memset(&run, 0, sizeof(run));
                run.row = (unsigned char)(r + 1);
                run.col = (unsigned char)c;
                run.colour = (unsigned char)(style & 7);
                run.italic = (unsigned char)((style >> 3) & 1);
                run.underline = (unsigned char)((style >> 4) & 1);
            }
            len = put_utf8(run.text, len, CC608_TEXT, ch);
        }
    }
    if (s->sent_any && pg.runs == s->last.runs && !memcmp(pg.run, s->last.run, sizeof(pg.run[0]) * (size_t)pg.runs))
        return;
    if (!s->sent_any && pg.runs == 0)
        return;
    s->last = pg;
    s->sent_any = 1;
    if (s->callback)
        s->callback(s->user, &pg);
}

/* the caption bytes that came with one picture: triplets of (kind, byte, byte) */
static void picture_bytes(cc608_t *s, const unsigned char *d, int n, long long pts)
{
    int k;
    for (k = 0; k + 3 <= n; k += 3)
        if ((d[k] & 0x04) && (d[k] & 0x03) == 0)     /* valid, and from the first field: that is where CC1 is */
            pair(s, d[k + 1], d[k + 2]);
    if (s->dirty)
        report(s, pts);
}

/* a "GA94" block: type 3 holds the caption triplets. Copies them out; returns how many bytes. */
static int ga94(const unsigned char *p, int n, unsigned char *out, int room)
{
    int count;
    if (n < 7 || memcmp(p, "GA94", 4) || p[4] != 3 || !(p[5] & 0x40))
        return 0;
    count = (p[5] & 0x1F) * 3;
    if (7 + count > n || count > room)
        return 0;
    memcpy(out, p + 7, (size_t)count);
    return count;
}

/* ---- the start of one video packet: its caption bytes, in the order pictures are shown ---- */
static void video_head(cc608_t *s)
{
    const unsigned char *p = s->head;
    unsigned char bytes[96];
    int n = s->head_len, at, k, got = 0, kind = 0;        /* kind: 1 I, 2 P, 3 B (MPEG-2) */
    long long pts = -1;
    if (n < 10 || p[0] || p[1] || p[2] != 1)
        return;
    at = 9 + p[8];
    if ((p[7] & 0x80) && p[8] >= 5 && n >= 14)
        pts = ((long long)((p[9] >> 1) & 7) << 30) | ((long long)p[10] << 22) | ((long long)(p[11] >> 1) << 15) |
              ((long long)p[12] << 7) | (p[13] >> 1);
    for (k = at; k + 5 < n; k++) {
        if (p[k] || p[k + 1] || p[k + 2] != 1)
            continue;
        if (s->stream_type == 2) {
            if (p[k + 3] == 0x00)
                kind = (p[k + 5] >> 3) & 7;
            else if (p[k + 3] == 0xB2 && !got)
                got = ga94(p + k + 4, n - k - 4, bytes, (int)sizeof(bytes));
            else if (p[k + 3] == 0x01)
                break;                               /* the picture's own data begins: no more headers */
        } else if ((p[k + 3] & 31) == 6 && !got) {   /* H.264 extra information: 0xB5 0x00 0x31 "GA94" */
            int j;
            for (j = k + 4; j + 10 < n && j < k + 64; j++)
                if (p[j] == 0xB5 && p[j + 1] == 0 && p[j + 2] == 0x31 && !memcmp(p + j + 3, "GA94", 4)) {
                    got = ga94(p + j + 3, n - j - 3, bytes, (int)sizeof(bytes));
                    break;
                }
        } else if ((p[k + 3] & 31) == 1 || (p[k + 3] & 31) == 5)
            break;
    }
    s->pictures++;
    if (s->stream_type == 2 && kind != 3) {
        /* A picture others are built from (I or P) is sent ahead of the B pictures shown before it: its
         * caption bytes wait until the next such picture arrives. */
        if (s->held_len)
            picture_bytes(s, s->held, s->held_len, s->held_pts);
        memcpy(s->held, bytes, (size_t)(got > (int)sizeof(s->held) ? (int)sizeof(s->held) : got));
        s->held_len = got > (int)sizeof(s->held) ? (int)sizeof(s->held) : got;
        s->held_pts = pts;
    } else if (got)
        picture_bytes(s, bytes, got, pts);
}

/* ---- the stream's tables ---- */
static void pat_section(cc608_t *s, const unsigned char *t, int n)
{
    int i;
    if (t[0] != 0 || n < 12 || section_crc(t, n) != 0)
        return;
    for (i = 8; i + 4 <= n - 4; i += 4) {
        unsigned program = (t[i] << 8) | t[i + 1], pid = ((t[i + 2] & 0x1F) << 8) | t[i + 3];
        if (program && (!s->program || program == s->program)) {
            if (pid != s->pmt_pid) {
                s->pmt_pid = pid;
                s->pmt.on = 0;
                s->pmt.cc = -1;
            }
            return;
        }
    }
}

static void pmt_section(cc608_t *s, const unsigned char *t, int n)
{
    int i;
    if (t[0] != 2 || n < 16 || section_crc(t, n) != 0)
        return;
    if (s->program && (unsigned)((t[3] << 8) | t[4]) != s->program)
        return;
    i = 12 + (((t[10] & 15) << 8) | t[11]);
    while (i + 5 <= n - 4) {
        int kind = t[i];
        unsigned pid = ((t[i + 1] & 0x1F) << 8) | t[i + 2];
        if (kind == 0x01 || kind == 0x02 || kind == 0x1B) {
            if (pid != s->video_pid) {
                s->collecting = 0;
                s->cc = -1;
                s->held_len = 0;
            }
            s->video_pid = pid;
            s->stream_type = kind == 0x1B ? 0x1B : 2;
            return;
        }
        i += 5 + (((t[i + 3] & 15) << 8) | t[i + 4]);
    }
}

static void section_bytes(cc608_t *s, struct cc608_section_buffer *b, const unsigned char *d, int n, int is_pmt)
{
    while (n > 0) {
        int take = n;
        if (!b->on) {
            if (d[0] == 0xFF)
                return;
            b->on = 1;
            b->len = 0;
            b->need = 0;
        }
        if (b->need) {
            if (take > b->need - b->len) take = b->need - b->len;
        } else if (take > 3 - b->len)
            take = 3 - b->len;
        memcpy(b->buf + b->len, d, (size_t)take);
        b->len += take;
        d += take;
        n -= take;
        if (!b->need && b->len >= 3) {
            b->need = 3 + (((b->buf[1] & 15) << 8) | b->buf[2]);
            if (b->need > 1024) {
                b->on = 0;
                return;
            }
        }
        if (b->need && b->len >= b->need) {
            if (is_pmt)
                pmt_section(s, b->buf, b->need);
            else
                pat_section(s, b->buf, b->need);
            b->on = 0;
        }
    }
}

static void table_packet(cc608_t *s, struct cc608_section_buffer *b, const unsigned char *p, int off, int is_pmt)
{
    int cc = p[3] & 15;
    if (b->cc >= 0 && cc != ((b->cc + 1) & 15)) {
        if (cc == b->cc)
            return;
        b->on = 0;
    }
    b->cc = cc;
    if (p[1] & 0x40) {
        int ptr = p[off];
        if (off + 1 + ptr > 188) {
            b->on = 0;
            return;
        }
        if (b->on)
            section_bytes(s, b, p + off + 1, ptr, is_pmt);
        b->on = 0;
        section_bytes(s, b, p + off + 1 + ptr, 188 - off - 1 - ptr, is_pmt);
    } else if (b->on)
        section_bytes(s, b, p + off, 188 - off, is_pmt);
}

void cc608_init(cc608_t *s, unsigned program, cc608_callback callback, void *user)
{
    memset(s, 0, sizeof(*s));
    s->program = program;
    s->callback = callback;
    s->user = user;
    s->pat.cc = s->pmt.cc = s->cc = -1;
    s->channel = 1;
    s->row = CC608_ROWS - 1;
}

void cc608_set_stream(cc608_t *s, unsigned pid, int codec)
{
    s->fixed = 1;
    s->video_pid = pid;
    s->stream_type = codec == 2 ? 2 : 0x1B;
    s->collecting = 0;
    s->cc = -1;
}

void cc608_feed(cc608_t *s, const unsigned char *p)
{
    unsigned pid;
    int off = 4, cc, n;
    if (p[0] != 0x47 || (p[1] & 0x80) || !(p[3] & 0x10))
        return;
    pid = ((p[1] & 0x1F) << 8) | p[2];
    if (p[3] & 0x20)
        off += 1 + p[4];
    if (off >= 188)
        return;
    if (!s->fixed) {
        if (pid == 0) {
            table_packet(s, &s->pat, p, off, 0);
            return;
        }
        if (s->pmt_pid && pid == s->pmt_pid) {
            table_packet(s, &s->pmt, p, off, 1);
            return;
        }
    }
    if (!s->video_pid || pid != s->video_pid)
        return;
    cc = p[3] & 15;
    if (s->cc >= 0 && cc != ((s->cc + 1) & 15) && cc != s->cc)
        s->collecting = 0;
    s->cc = cc;
    if (p[1] & 0x40) {
        if (s->collecting && s->head_len)
            video_head(s);
        s->collecting = 1;
        s->head_len = 0;
    }
    if (!s->collecting)
        return;
    n = 188 - off;
    if (n > (int)sizeof(s->head) - s->head_len)
        n = (int)sizeof(s->head) - s->head_len;
    memcpy(s->head + s->head_len, p + off, (size_t)n);
    s->head_len += n;
    if (s->head_len == (int)sizeof(s->head)) {
        video_head(s);
        s->collecting = 0;
    }
}

void cc608_feed_many(cc608_t *s, const unsigned char *packets, size_t bytes)
{
    size_t i;
    for (i = 0; i + 188 <= bytes; i += 188)
        cc608_feed(s, packets + i);
}

int cc608_json(const struct cc608_page *page, char *out, size_t room)
{
    size_t at;
    int i;
    if (room < 64)
        return -1;
    at = (size_t)sprintf(out, "{\"pts\":%lld,\"lines\":[", page->pts);
    for (i = 0; i < page->runs; i++) {
        const struct cc608_run *r = &page->run[i];
        const char *t;
        if (at + 110 + 6 * strlen(r->text) >= room)
            return -1;
        at += (size_t)sprintf(out + at, "%s{\"row\":%d,\"col\":%d,\"colour\":%d,\"italic\":%d,\"underline\":%d,\"text\":\"", i ? "," : "",
                              r->row, r->col, r->colour, r->italic, r->underline);
        for (t = r->text; *t; t++) {
            unsigned char c = (unsigned char)*t;
            if (c == '"' || c == '\\') {
                out[at++] = '\\';
                out[at++] = (char)c;
            } else if (c < 0x20)
                at += (size_t)sprintf(out + at, "\\u%04x", c);
            else
                out[at++] = (char)c;
        }
        out[at++] = '"';
        out[at++] = '}';
    }
    if (at + 3 >= room)
        return -1;
    out[at++] = ']';
    out[at++] = '}';
    out[at] = 0;
    return (int)at;
}
