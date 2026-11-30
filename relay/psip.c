/* Now and next from ATSC programme tables (PSIP). See psip.h.
 *
 * Standards followed: ISO/IEC 13818-1 (sections, CRC) and ATSC A/65: the master guide table (which
 * packets hold which tables), the terrestrial channel table, the system time table, the event
 * information table for the first three hours, and the extended text table for descriptions.
 *
 * Text: plain and two-byte Unicode strings are read. A/65 also allows a compressed form with fixed
 * Huffman tables; strings sent that way are left empty and counted (packed_text).
 */
#include "psip.h"

#include <stdio.h>
#include <string.h>

#define PID_BASE 0x1FFB
#define GPS_TO_UNIX 315964800ll                     /* 6 January 1980, when the GPS clock began */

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

static int put_utf8(char *out, int at, int room, unsigned c)
{
    if (c < 0x20)
        c = ' ';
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

/* A/65's "multiple string structure": several strings, one for each language, each in segments. The
 * first string is taken. Returns the length written. */
static int text(psip_t *p, const unsigned char *d, int n, char *out, int room)
{
    int at = 0, i = 0, strings, segments, k;
    out[0] = 0;
    if (n < 1)
        return 0;
    strings = d[i++];
    if (strings < 1 || i + 4 > n)
        return 0;
    i += 3;                                         /* language */
    segments = d[i++];
    for (k = 0; k < segments && i + 3 <= n; k++) {
        int compression = d[i], mode = d[i + 1], bytes = d[i + 2], j;
        i += 3;
        if (i + bytes > n)
            break;
        if (compression != 0)
            p->packed_text++;
        else if (mode == 0x3F) {
            for (j = 0; j + 1 < bytes; j += 2)
                at = put_utf8(out, at, room, (unsigned)((d[i + j] << 8) | d[i + j + 1]));
        } else if (mode <= 0x33)
            for (j = 0; j < bytes; j++)
                at = put_utf8(out, at, room, (unsigned)((mode << 8) | d[i + j]));
        i += bytes;
    }
    while (at > 0 && out[at - 1] == ' ')
        at--;
    out[at] = 0;
    return at;
}

static struct psip_channel *by_source(psip_t *p, unsigned source_id)
{
    int i;
    for (i = 0; i < p->channels; i++)
        if (p->channel[i].source_id == source_id)
            return &p->channel[i];
    return NULL;
}

/* ---- the tables ---- */
static void guide_table(psip_t *p, const unsigned char *s, int n)      /* which packets hold which tables */
{
    int count = (s[9] << 8) | s[10], i = 11, k;
    for (k = 0; k < count && i + 11 <= n - 4; k++) {
        unsigned type = (s[i] << 8) | s[i + 1], pid = ((s[i + 2] & 0x1F) << 8) | s[i + 3];
        int dlen = ((s[i + 9] & 15) << 8) | s[i + 10];
        if (type == 0x0100 && pid != p->events.pid) {              /* the first three hours of programmes */
            p->events.pid = pid;
            p->events.on = 0;
            p->events.cc = -1;
        } else if (type == 0x0200 && pid != p->texts.pid) {        /* and their descriptions */
            p->texts.pid = pid;
            p->texts.on = 0;
            p->texts.cc = -1;
        }
        i += 11 + dlen;
    }
}

static void channel_table(psip_t *p, const unsigned char *s, int n)
{
    int count = s[9], i = 10, k, j;
    for (k = 0; k < count && i + 32 <= n - 4; k++) {
        unsigned program = (s[i + 24] << 8) | s[i + 25], source = (s[i + 28] << 8) | s[i + 29];
        int dlen = ((s[i + 30] & 3) << 8) | s[i + 31], at = 0;
        struct psip_channel *c = NULL;
        for (j = 0; j < p->channels; j++)
            if (p->channel[j].program == program)
                c = &p->channel[j];
        if (!c && p->channels < PSIP_MAX_CHANNELS && program) {
            c = &p->channel[p->channels++];
            memset(c, 0, sizeof(*c));
            c->program = program;
        }
        if (c) {
            if (c->source_id != source)
                c->events = 0;
            c->source_id = source;
            c->major = ((s[i + 14] & 15) << 6) | (s[i + 15] >> 2);
            c->minor = ((s[i + 15] & 3) << 8) | s[i + 16];
            for (j = 0; j < 7; j++) {
                unsigned ch = (s[i + j * 2] << 8) | s[i + j * 2 + 1];
                if (ch)
                    at = put_utf8(c->name, at, (int)sizeof(c->name), ch);
            }
            c->name[at] = 0;
        }
        i += 32 + dlen;
    }
}

static void event_table(psip_t *p, const unsigned char *s, int n)
{
    struct psip_channel *c = by_source(p, (s[3] << 8) | s[4]);
    int count = s[9], i = 10, k;
    if (!c)
        return;                                     /* the channel table has not been seen yet */
    if (s[6] == 0)
        c->events = 0;                              /* the first section: the list starts again */
    for (k = 0; k < count && i + 10 <= n - 4; k++) {
        unsigned id = ((s[i] & 0x3F) << 8) | s[i + 1];
        long long start = ((long long)s[i + 2] << 24) | (s[i + 3] << 16) | (s[i + 4] << 8) | s[i + 5];
        unsigned length = ((s[i + 6] & 15) << 16) | (s[i + 7] << 8) | s[i + 8];
        int tlen = s[i + 9], dlen, j;
        struct psip_event *e = NULL;
        if (i + 10 + tlen + 2 > n - 4)
            break;
        dlen = ((s[i + 10 + tlen] & 15) << 8) | s[i + 11 + tlen];
        for (j = 0; j < c->events; j++)
            if (c->ev[j].event_id == id)
                e = &c->ev[j];
        if (!e && c->events < PSIP_EVENTS) {
            e = &c->ev[c->events++];
            memset(e, 0, sizeof(*e));
        }
        if (e) {
            e->event_id = id;
            e->start = start;                       /* GPS seconds until the clock's offset is applied in psip_get */
            e->duration = length;
            text(p, s + i + 10, tlen, e->title, (int)sizeof(e->title));
        }
        i += 12 + tlen + dlen;
    }
}

static void text_table(psip_t *p, const unsigned char *s, int n)        /* a programme's description */
{
    unsigned source = (s[9] << 8) | s[10], low = (s[11] << 8) | s[12];
    struct psip_channel *c = by_source(p, source);
    int j;
    if (!c || (low & 3) != 2)                       /* 2 = about a programme, not about the channel */
        return;
    for (j = 0; j < c->events; j++)
        if (c->ev[j].event_id == (low >> 2))
            text(p, s + 13, n - 13 - 4, c->ev[j].text, (int)sizeof(c->ev[j].text));
}

static void one_section(psip_t *p, const unsigned char *s, int n)
{
    if (n < 14 || !(s[5] & 1))
        return;
    p->sections++;
    if (section_crc(s, n) != 0) {
        p->bad_sections++;
        return;
    }
    switch (s[0]) {
        case 0xC7: guide_table(p, s, n); break;
        case 0xC8: channel_table(p, s, n); break;
        case 0xCB: event_table(p, s, n); break;
        case 0xCC: text_table(p, s, n); break;
        case 0xCD:
            p->gps_offset = s[13];
            p->utc = (((long long)s[9] << 24) | (s[10] << 16) | (s[11] << 8) | s[12]) + GPS_TO_UNIX - p->gps_offset;
            break;
    }
}

/* ---- sections out of transport packets ---- */
static void section_bytes(psip_t *p, struct psip_section_buffer *b, const unsigned char *d, int n)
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
            if (b->need > 4096) {
                b->on = 0;
                return;
            }
        }
        if (b->need && b->len >= b->need) {
            one_section(p, b->buf, b->need);
            b->on = 0;
        }
    }
}

void psip_init(psip_t *p)
{
    memset(p, 0, sizeof(*p));
    p->base.pid = PID_BASE;
    p->base.cc = p->events.cc = p->texts.cc = -1;
}

void psip_feed(psip_t *p, const unsigned char *k)
{
    struct psip_section_buffer *b;
    unsigned pid;
    int off = 4, cc;
    if (k[0] != 0x47 || (k[1] & 0x80) || !(k[3] & 0x10))
        return;
    pid = ((k[1] & 0x1F) << 8) | k[2];
    if (pid == PID_BASE)
        b = &p->base;
    else if (p->events.pid && pid == p->events.pid)
        b = &p->events;
    else if (p->texts.pid && pid == p->texts.pid)
        b = &p->texts;
    else
        return;
    if (k[3] & 0x20)
        off += 1 + k[4];
    if (off >= 188)
        return;
    cc = k[3] & 15;
    if (b->cc >= 0 && cc != ((b->cc + 1) & 15)) {
        if (cc == b->cc)
            return;
        b->on = 0;
    }
    b->cc = cc;
    if (k[1] & 0x40) {
        int ptr = k[off];
        if (off + 1 + ptr > 188) {
            b->on = 0;
            return;
        }
        if (b->on)
            section_bytes(p, b, k + off + 1, ptr);
        b->on = 0;
        section_bytes(p, b, k + off + 1 + ptr, 188 - off - 1 - ptr);
    } else if (b->on)
        section_bytes(p, b, k + off, 188 - off);
}

void psip_feed_many(psip_t *p, const unsigned char *packets, size_t bytes)
{
    size_t i;
    for (i = 0; i + 188 <= bytes; i += 188)
        psip_feed(p, packets + i);
}

const struct psip_channel *psip_find(const psip_t *p, unsigned program)
{
    int i;
    for (i = 0; i < p->channels; i++)
        if (p->channel[i].program == program)
            return &p->channel[i];
    return NULL;
}

/* event times are kept as sent (GPS seconds); this gives one as seconds since 1970 UTC */
static long long unix_time(const psip_t *p, long long gps)
{
    return gps + GPS_TO_UNIX - p->gps_offset;
}

const struct psip_event *psip_get(const psip_t *p, unsigned program, int which)
{
    static struct psip_event out[2];
    const struct psip_channel *c = psip_find(p, program);
    const struct psip_event *now = NULL, *next = NULL;
    int i;
    if (!c || which < 0 || which > 1 || !c->events)
        return NULL;
    for (i = 0; i < c->events; i++) {
        long long start = unix_time(p, c->ev[i].start);
        if (p->utc ? (start <= p->utc && p->utc < start + c->ev[i].duration) : (!now || c->ev[i].start < now->start))
            now = &c->ev[i];
    }
    for (i = 0; i < c->events; i++) {
        const struct psip_event *e = &c->ev[i];
        if (now ? e->start > now->start : (p->utc && unix_time(p, e->start) > p->utc))
            if (!next || e->start < next->start)
                next = e;
    }
    if (!(which ? next : now))
        return NULL;
    out[which] = *(which ? next : now);
    out[which].start = unix_time(p, out[which].start);
    return &out[which];
}

static int json_string(char *out, size_t room, size_t at, const char *s)
{
    if (at + 1 >= room) return -1;
    out[at++] = '"';
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (at + 7 >= room) return -1;
        if (c == '"' || c == '\\') { out[at++] = '\\'; out[at++] = (char)c; }
        else if (c < 0x20) at += (size_t)sprintf(out + at, "\\u%04x", c);
        else out[at++] = (char)c;
    }
    if (at + 1 >= room) return -1;
    out[at++] = '"';
    return (int)at;
}

static int json_event(char *out, size_t room, size_t at, const struct psip_event *ev)
{
    int r;
    if (!ev) {
        if (at + 5 >= room) return -1;
        memcpy(out + at, "null", 4);
        return (int)at + 4;
    }
    if (at + 12 >= room) return -1;
    memcpy(out + at, "{\"title\":", 9);
    r = json_string(out, room, at + 9, ev->title);
    if (r < 0 || (size_t)r + 10 >= room) return -1;
    at = (size_t)r;
    memcpy(out + at, ",\"text\":", 8);
    r = json_string(out, room, at + 8, ev->text);
    if (r < 0 || (size_t)r + 96 >= room) return -1;
    at = (size_t)r;
    at += (size_t)sprintf(out + at, ",\"start\":%lld,\"duration\":%u,\"rating\":0}", ev->start, ev->duration);
    return (int)at;
}

int psip_json(const psip_t *p, unsigned program, char *out, size_t room)
{
    const struct psip_channel *c = psip_find(p, program);
    struct psip_event now, next;
    const struct psip_event *e;
    int have_now = 0, have_next = 0, r;
    size_t at;
    if (room < 160)
        return -1;
    if ((e = psip_get(p, program, 0)) != NULL) { now = *e; have_now = 1; }
    if ((e = psip_get(p, program, 1)) != NULL) { next = *e; have_next = 1; }
    at = (size_t)sprintf(out, "{\"service\":%u,\"name\":", program);
    r = json_string(out, room, at, c ? c->name : "");
    if (r < 0 || (size_t)r + 60 >= room) return -1;
    at = (size_t)r;
    at += (size_t)sprintf(out + at, ",\"number\":\"%u.%u\",\"now\":", c ? c->major : 0, c ? c->minor : 0);
    r = json_event(out, room, at, have_now ? &now : NULL);
    if (r < 0 || (size_t)r + 10 >= room) return -1;
    at = (size_t)r;
    memcpy(out + at, ",\"next\":", 8);
    r = json_event(out, room, at + 8, have_next ? &next : NULL);
    if (r < 0 || (size_t)r + 2 >= room) return -1;
    at = (size_t)r;
    out[at++] = '}';
    out[at] = 0;
    return (int)at;
}
