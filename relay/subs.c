/* Teletext subtitles from a DVB transport stream. See subs.h.
 *
 * Standards followed: ISO/IEC 13818-1 (tables, PES packets), EN 300 472 (teletext carried in DVB), and
 * ETS 300 706 (teletext itself: page headers, the 8/4 error-correcting code, spacing attributes, the
 * Latin character set and its national variants).
 *
 * Not handled: the enhancement packets (X/26, X/28, M/29) that add accented letters and other character
 * sets. English subtitles do not need them; text in other languages would lose its accents.
 */
#include "subs.h"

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

/* ---- teletext's own codes ---- */

/* Teletext sends each byte lowest bit first; DVB stores them the other way round. */
static unsigned reverse(unsigned v)
{
    v = ((v & 0xF0) >> 4) | ((v & 0x0F) << 4);
    v = ((v & 0xCC) >> 2) | ((v & 0x33) << 2);
    v = ((v & 0xAA) >> 1) | ((v & 0x55) << 1);
    return v;
}

static int bit(unsigned v, int n) { return (int)((v >> n) & 1); }

/* The 8/4 code: four data bits protected by four check bits. Takes the byte in teletext's own bit
 * order (bit 0 sent first: P1 D1 P2 D2 P3 D3 P4 D4). One wrong bit is put right; two are refused (-1). */
static int unham(unsigned v)
{
    int a = bit(v, 0) ^ bit(v, 1) ^ bit(v, 5) ^ bit(v, 7);
    int b = bit(v, 1) ^ bit(v, 2) ^ bit(v, 3) ^ bit(v, 7);
    int c = bit(v, 1) ^ bit(v, 3) ^ bit(v, 4) ^ bit(v, 5);
    int d = bit(v, 0) ^ bit(v, 1) ^ bit(v, 2) ^ bit(v, 3) ^ bit(v, 4) ^ bit(v, 5) ^ bit(v, 6) ^ bit(v, 7);
    if (!(a && b && c)) {
        if (d)
            return -1;                               /* two bits wrong */
        if (!a && !b && !c) v ^= 1u << 1;            /* D1 */
        else if (a && !b && !c) v ^= 1u << 3;        /* D2 */
        else if (!a && b && !c) v ^= 1u << 5;        /* D3 */
        else if (!a && !b && c) v ^= 1u << 7;        /* D4 */
        /* otherwise one of the check bits was wrong: the data is good */
    }
    return bit(v, 1) | (bit(v, 3) << 1) | (bit(v, 5) << 2) | (bit(v, 7) << 3);
}

static int odd_parity(unsigned v)
{
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return (int)(v & 1);
}

/* The Latin set is ASCII except at thirteen places, which depend on the language the page declares. */
static const unsigned char option_place[13] = { 0x23, 0x24, 0x40, 0x5B, 0x5C, 0x5D, 0x5E, 0x5F, 0x60, 0x7B, 0x7C, 0x7D, 0x7E };
static const unsigned short option_char[7][13] = {
    /* English    */ { 0x00A3, 0x0024, 0x0040, 0x2190, 0x00BD, 0x2192, 0x2191, 0x0023, 0x2015, 0x00BC, 0x2016, 0x00BE, 0x00F7 },
    /* German     */ { 0x0023, 0x0024, 0x00A7, 0x00C4, 0x00D6, 0x00DC, 0x005E, 0x005F, 0x00B0, 0x00E4, 0x00F6, 0x00FC, 0x00DF },
    /* Swedish    */ { 0x0023, 0x00A4, 0x00C9, 0x00C4, 0x00D6, 0x00C5, 0x00DC, 0x005F, 0x00E9, 0x00E4, 0x00F6, 0x00E5, 0x00FC },
    /* Italian    */ { 0x00A3, 0x0024, 0x00E9, 0x00B0, 0x00E7, 0x2192, 0x2191, 0x0023, 0x00F9, 0x00E0, 0x00F2, 0x00E8, 0x00EC },
    /* French     */ { 0x00E9, 0x00EF, 0x00E0, 0x00EB, 0x00EA, 0x00F9, 0x00EE, 0x0023, 0x00E8, 0x00E2, 0x00F4, 0x00FB, 0x00E7 },
    /* Portuguese, Spanish */ { 0x00E7, 0x0024, 0x00A1, 0x00E1, 0x00E9, 0x00ED, 0x00F3, 0x00FA, 0x00BF, 0x00FC, 0x00F1, 0x00E8, 0x00E0 },
    /* Czech, Slovak */ { 0x0023, 0x016F, 0x010D, 0x0165, 0x017E, 0x00FD, 0x00ED, 0x0159, 0x00E9, 0x00E1, 0x011B, 0x00FA, 0x0161 }
};

static unsigned to_unicode(unsigned c, int option)
{
    int i;
    if (c == 0x7F)
        return 0x25A0;
    for (i = 0; i < 13; i++)
        if (option_place[i] == c)
            return option_char[option < 7 ? option : 0][i];
    return c;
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

/* ---- a finished page: what is inside its boxes becomes runs of text ---- */
static void close_run(struct subs_page *pg, struct subs_run *run, int *len)
{
    while (*len > 0 && run->text[*len - 1] == ' ')
        (*len)--;
    run->text[*len] = 0;
    if (*len > 0 && pg->runs < SUBS_MAX_RUNS)
        pg->run[pg->runs++] = *run;
    *len = 0;
}

static void finish_page(subs_t *s)
{
    struct subs_page pg;
    int row, col;
    memset(&pg, 0, sizeof(pg));
    pg.pts = s->page_pts;
    for (row = 1; row <= 23; row++) {
        struct subs_run run;
        int len = 0, boxed = 0, mosaic = 0, colour = 7, tall = 0;
        memset(&run, 0, sizeof(run));
        for (col = 0; col < 40; col++) {
            unsigned c = s->cell[row][col];
            if (c < 0x20) {                          /* a spacing attribute: shows as a space, changes what follows */
                if (boxed && len > 0 && len + 1 < SUBS_TEXT)
                    run.text[len++] = ' ';
                if (c <= 0x07) {
                    if ((int)c != colour)
                        close_run(&pg, &run, &len);
                    colour = (int)c;
                    mosaic = 0;
                } else if (c >= 0x10 && c <= 0x17) {
                    close_run(&pg, &run, &len);
                    colour = (int)c - 0x10;
                    mosaic = 1;
                } else if (c == 0x0B)
                    boxed = 1;
                else if (c == 0x0A) {
                    close_run(&pg, &run, &len);
                    boxed = 0;
                } else if (c == 0x0D || c == 0x0F)
                    tall = 1;
                else if (c == 0x0C) {
                    close_run(&pg, &run, &len);
                    tall = 0;
                }
                continue;
            }
            if (!boxed)
                continue;
            if (mosaic && (c & 0x20))                /* block graphics, not letters */
                c = ' ';
            if (len == 0) {
                if (c == ' ')
                    continue;
                run.row = (unsigned char)row;
                run.col = (unsigned char)col;
                run.colour = (unsigned char)colour;
                run.tall = (unsigned char)tall;
            }
            len = put_utf8(run.text, len, SUBS_TEXT, to_unicode(c, s->option));
        }
        close_run(&pg, &run, &len);
    }
    s->pages++;
    if (s->sent_any && pg.runs == s->last.runs &&
        !memcmp(pg.run, s->last.run, sizeof(pg.run[0]) * (size_t)pg.runs))
        return;                                      /* the same subtitle sent again */
    if (!s->sent_any && pg.runs == 0)
        return;                                      /* nothing on screen, and nothing to clear */
    s->last = pg;
    s->sent_any = 1;
    if (s->callback)
        s->callback(s->user, &pg);
}

/* ---- one teletext line: 2 address bytes and 40 bytes of data, as stored in the stream ---- */
static void teletext_line(subs_t *s, const unsigned char *d)
{
    unsigned char b[40];
    int a0, a1, address, magazine, y, i;
    a0 = unham(reverse(d[0]));
    a1 = unham(reverse(d[1]));
    s->lines++;
    if (a0 < 0 || a1 < 0) {
        s->bad_lines++;
        return;
    }
    address = (a1 << 4) | a0;
    magazine = address & 7;
    if (!magazine)
        magazine = 8;
    y = address >> 3;
    for (i = 0; i < 40; i++)
        b[i] = (unsigned char)reverse(d[2 + i]);

    if (y == 0) {                                    /* a page header */
        int units = unham(b[0]), tens = unham(b[1]), c4 = unham(b[3]), c11 = unham(b[7]);
        int serial = c11 < 0 ? 1 : (c11 & 1);
        if (s->receiving && (serial || (unsigned)magazine == s->magazine)) {
            s->receiving = 0;
            finish_page(s);
        }
        if (units < 0 || tens < 0 || (unsigned)magazine != s->magazine || (unsigned)((tens << 4) | units) != s->page)
            return;
        s->receiving = 1;
        s->page_pts = s->pes_pts;
        if (c4 < 0 || (c4 & 8))                      /* "erase page": always set on a new subtitle */
            memset(s->cell, ' ', sizeof(s->cell));
        if (c11 >= 0)                                /* the language bits are sent most significant first */
            s->option = (bit((unsigned)c11, 1) << 2) | (bit((unsigned)c11, 2) << 1) | bit((unsigned)c11, 3);
        return;
    }
    if (!s->receiving || (unsigned)magazine != s->magazine || y > 23)
        return;
    for (i = 0; i < 40; i++)
        if (odd_parity(b[i]))                        /* a damaged character keeps what was there */
            s->cell[y][i] = b[i] & 0x7F;
}

/* ---- one PES packet of the teletext stream ---- */
static void teletext_pes(subs_t *s, const unsigned char *p, int n)
{
    int at;
    if (n < 10 || p[0] || p[1] || p[2] != 1 || p[3] != 0xBD)
        return;
    at = 9 + p[8];
    if ((p[7] & 0x80) && p[8] >= 5 && n >= 14)
        s->pes_pts = ((long long)((p[9] >> 1) & 7) << 30) | ((long long)p[10] << 22) | ((long long)(p[11] >> 1) << 15) |
                     ((long long)p[12] << 7) | (p[13] >> 1);
    else
        s->pes_pts = -1;
    if (at >= n || p[at] < 0x10 || p[at] > 0x1F)     /* data identifier: EBU teletext */
        return;
    at++;
    while (at + 2 <= n) {
        int id = p[at], len = p[at + 1];
        if (at + 2 + len > n)
            break;
        if ((id == 0x02 || id == 0x03) && len == 0x2C && p[at + 3] == 0xE4)
            teletext_line(s, p + at + 4);            /* past the line number and the framing code */
        at += 2 + len;
    }
}

/* ---- the stream's tables: which packets hold this service's teletext, and which page is subtitles ---- */
static void pat_section(subs_t *s, const unsigned char *t, int n)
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

static void pmt_section(subs_t *s, const unsigned char *t, int n)
{
    int i;
    if (t[0] != 2 || n < 16 || section_crc(t, n) != 0)
        return;
    if (s->program && (unsigned)((t[3] << 8) | t[4]) != s->program)
        return;
    i = 12 + (((t[10] & 15) << 8) | t[11]);
    while (i + 5 <= n - 4) {
        unsigned pid = ((t[i + 1] & 0x1F) << 8) | t[i + 2];
        int dlen = ((t[i + 3] & 15) << 8) | t[i + 4], k = i + 5, end = k + dlen;
        if (end > n - 4)
            return;
        while (k + 2 <= end && k + 2 + t[k + 1] <= end) {
            if (t[k] == 0x56) {                      /* teletext descriptor: language, kind and page, five bytes each */
                int m;
                for (m = k + 2; m + 5 <= k + 2 + t[k + 1]; m += 5) {
                    int kind = t[m + 3] >> 3;
                    if (kind == 2 || kind == 5) {    /* subtitles, or subtitles for the hard of hearing */
                        unsigned magazine = t[m + 3] & 7;
                        if (pid != s->text_pid) {
                            s->pes_on = 0;
                            s->pes_cc = -1;
                            s->receiving = 0;
                        }
                        s->text_pid = pid;
                        s->magazine = magazine ? magazine : 8;
                        s->page = t[m + 4];
                        return;
                    }
                }
            }
            k += 2 + t[k + 1];
        }
        i = end;
    }
}

static void section_bytes(subs_t *s, struct subs_section_buffer *b, const unsigned char *d, int n, int is_pmt)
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

static void table_packet(subs_t *s, struct subs_section_buffer *b, const unsigned char *p, int off, int is_pmt)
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

void subs_init(subs_t *s, unsigned program, subs_callback callback, void *user)
{
    memset(s, 0, sizeof(*s));
    s->program = program;
    s->callback = callback;
    s->user = user;
    s->pat.cc = s->pmt.cc = s->pes_cc = -1;
    s->pes_pts = s->page_pts = -1;
    memset(s->cell, ' ', sizeof(s->cell));
}

void subs_set_stream(subs_t *s, unsigned pid, unsigned magazine, unsigned page)
{
    s->fixed = 1;
    s->text_pid = pid;
    s->magazine = magazine ? magazine : 8;
    s->page = page;
    s->pes_on = 0;
    s->pes_cc = -1;
    s->receiving = 0;
}

void subs_feed(subs_t *s, const unsigned char *p)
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
    if (!s->text_pid || pid != s->text_pid)
        return;
    cc = p[3] & 15;
    if (s->pes_cc >= 0 && cc != ((s->pes_cc + 1) & 15)) {
        if (cc == s->pes_cc)
            return;
        s->pes_on = 0;                               /* packets were lost: drop the half-built one */
    }
    s->pes_cc = cc;
    if (p[1] & 0x40) {                               /* a new PES packet starts here */
        if (s->pes_on && s->pes_len > 0 && !s->pes_need)
            teletext_pes(s, s->pes, s->pes_len);     /* one whose length was not given ends when the next begins */
        s->pes_on = 1;
        s->pes_len = 0;
        s->pes_need = 0;
    }
    if (!s->pes_on)
        return;
    n = 188 - off;
    if (s->pes_len + n > (int)sizeof(s->pes)) {
        s->pes_on = 0;
        return;
    }
    memcpy(s->pes + s->pes_len, p + off, (size_t)n);
    s->pes_len += n;
    if (!s->pes_need && s->pes_len >= 6) {
        int len = (s->pes[4] << 8) | s->pes[5];
        if (len)
            s->pes_need = 6 + len;
    }
    if (s->pes_need && s->pes_len >= s->pes_need) {
        teletext_pes(s, s->pes, s->pes_need);
        s->pes_on = 0;
    }
}

void subs_feed_many(subs_t *s, const unsigned char *packets, size_t bytes)
{
    size_t i;
    for (i = 0; i + 188 <= bytes; i += 188)
        subs_feed(s, packets + i);
}

int subs_json(const struct subs_page *page, char *out, size_t room)
{
    size_t at;
    int i;
    if (room < 64)
        return -1;
    at = (size_t)sprintf(out, "{\"pts\":%lld,\"lines\":[", page->pts);
    for (i = 0; i < page->runs; i++) {
        const struct subs_run *r = &page->run[i];
        const char *t;
        if (at + 80 + 6 * strlen(r->text) >= room)
            return -1;
        at += (size_t)sprintf(out + at, "%s{\"row\":%d,\"col\":%d,\"colour\":%d,\"tall\":%d,\"text\":\"", i ? "," : "",
                              r->row, r->col, r->colour, r->tall);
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
