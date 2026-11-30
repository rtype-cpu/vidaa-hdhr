/* Now and next from a DVB transport stream. See eit.h.
 *
 * Standards followed: ISO/IEC 13818-1 (sections in transport packets, CRC), EN 300 468 (the event
 * information table, descriptors, dates and text). The "present/following, this transport stream" table
 * (number 0x4E) is always kept; the schedule tables (0x50 onwards) only when eit_schedule_want() asks.
 */
#include "eit.h"

#include <stdio.h>
#include <string.h>

#define PID_EIT 0x12
#define PID_TDT 0x14

/* ---- the CRC every section ends with: over a whole good section it comes to zero ---- */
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

/* ---- text ---- */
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

/* ISO 6937 as DVB uses it, 0xA0 to 0xFF. 0 = nothing there. 0xC1 to 0xCF are accents that come BEFORE
 * their letter; they are given here as Unicode's combining marks and put after it. */
static const unsigned short iso6937[96] = {
    0x00A0, 0x00A1, 0x00A2, 0x00A3, 0x20AC, 0x00A5, 0,      0x00A7, 0x00A4, 0x2018, 0x201C, 0x00AB, 0x2190, 0x2191, 0x2192, 0x2193,
    0x00B0, 0x00B1, 0x00B2, 0x00B3, 0x00D7, 0x00B5, 0x00B6, 0x00B7, 0x00F7, 0x2019, 0x201D, 0x00BB, 0x00BC, 0x00BD, 0x00BE, 0x00BF,
    0,      0x0300, 0x0301, 0x0302, 0x0303, 0x0304, 0x0306, 0x0307, 0x0308, 0,      0x030A, 0x0327, 0,      0x030B, 0x0328, 0x030C,
    0x2015, 0x00B9, 0x00AE, 0x00A9, 0x2122, 0x266A, 0x00AC, 0x00A6, 0,      0,      0,      0,      0x215B, 0x215C, 0x215D, 0x215E,
    0x2126, 0x00C6, 0x0110, 0x00AA, 0x0126, 0,      0x0132, 0x013F, 0x0141, 0x00D8, 0x0152, 0x00BA, 0x00DE, 0x0166, 0x014A, 0x0149,
    0x0138, 0x00E6, 0x0111, 0x00F0, 0x0127, 0x0131, 0x0133, 0x0140, 0x0142, 0x00F8, 0x0153, 0x00DF, 0x00FE, 0x0167, 0x014B, 0x00AD
};

int eit_text(const unsigned char *in, int n, char *out, int room)
{
    /* kind: 0 = the default table (ISO 6937), 1 = one byte is one Unicode point (ISO 8859-1, and near
     * enough -9 and -15), 2 = some other 8859 table (letters above 0x9F are not known: '?'), 3 = two-byte
     * Unicode, 4 = UTF-8 already */
    int kind = 0, at = 0, i = 0;
    unsigned accent = 0;
    if (room < 1)
        return 0;
    if (n > 0 && in[0] < 0x20) {
        unsigned sel = in[0];
        i = 1;
        if (sel == 0x10 && n >= 3) {                 /* 0x10 0x00 n: ISO 8859-n */
            kind = (in[2] == 1 || in[2] == 9 || in[2] == 15) ? 1 : 2;
            i = 3;
        } else if (sel == 0x11)
            kind = 3;
        else if (sel == 0x15)
            kind = 4;
        else if (sel == 0x05 || sel == 0x0B)         /* ISO 8859-9, -15 */
            kind = 1;
        else if (sel >= 0x01 && sel <= 0x0B)
            kind = 2;
        else if (sel == 0x1F && n >= 2)              /* a private compression: not readable here */
            n = 0;
    }
    for (; i < n; i++) {
        unsigned c = in[i];
        if (kind == 3) {
            if (i + 1 >= n)
                break;
            c = (c << 8) | in[++i];
            if (c == 0xE08A) c = ' ';
            else if (c >= 0xE080 && c <= 0xE09F) continue;
            at = put_utf8(out, at, room, c);
            continue;
        }
        if (kind == 4) {                             /* UTF-8: the control codes arrive as 0xC2 0x8x */
            if (c == 0xC2 && i + 1 < n && in[i + 1] >= 0x80 && in[i + 1] <= 0x9F) {
                if (in[i + 1] == 0x8A && at + 1 < room) out[at++] = ' ';
                i++;
                continue;
            }
            if (c < 0x20) c = ' ';
            if (at + 1 < room) out[at++] = (char)c;
            continue;
        }
        if (c < 0x20) { c = ' '; }
        else if (c >= 0x80 && c <= 0x9F) {           /* control codes: 0x8A is a line break, the rest are emphasis marks */
            if (c != 0x8A)
                continue;
            c = ' ';
        } else if (c >= 0xA0) {
            if (kind == 2)
                c = '?';
            else if (kind == 0) {
                unsigned u = iso6937[c - 0xA0];
                if (c >= 0xC1 && c <= 0xCF) { accent = u; continue; }
                if (!u)
                    continue;
                c = u;
            }
        }
        at = put_utf8(out, at, room, c);
        if (accent) {
            at = put_utf8(out, at, room, accent);
            accent = 0;
        }
    }
    while (at > 0 && out[at - 1] == ' ')
        at--;
    out[at] = 0;
    return at;
}

/* ---- dates ---- */
static unsigned bcd(unsigned v) { return (v >> 4) * 10 + (v & 15); }

/* five bytes: a day number (Modified Julian Date) and the time of day as six decimal digits, UTC */
static long long dvb_time(const unsigned char *p)
{
    long mjd = ((long)p[0] << 8) | p[1];
    if (mjd == 0xFFFF && p[2] == 0xFF)
        return 0;                                    /* "not given" */
    return ((long long)mjd - 40587) * 86400 + bcd(p[2]) * 3600 + bcd(p[3]) * 60 + bcd(p[4]);
}

/* ---- the tables ---- */
static struct eit_service *service_for(eit_t *e, unsigned service_id, int make)
{
    int i;
    for (i = 0; i < e->services; i++)
        if (e->service[i].service_id == service_id)
            return &e->service[i];
    if (!make || e->services >= EIT_MAX_SERVICES)
        return NULL;
    memset(&e->service[e->services], 0, sizeof(e->service[0]));
    e->service[e->services].service_id = service_id;
    return &e->service[e->services++];
}

static void add_text(char *to, int room, const unsigned char *in, int n)
{
    int have = (int)strlen(to);
    if (have && have + 2 < room) {
        to[have++] = ' ';
        to[have] = 0;
    }
    eit_text(in, n, to + have, room - have);
}

static void read_event(struct eit_event *ev, const unsigned char *p, int dlen)
{
    const unsigned char *d = p + 12, *end = d + dlen;
    memset(ev, 0, sizeof(*ev));
    ev->event_id = (p[0] << 8) | p[1];
    ev->start = dvb_time(p + 2);
    ev->duration = bcd(p[7]) * 3600 + bcd(p[8]) * 60 + bcd(p[9]);
    ev->running = p[10] >> 5;
    ev->genre = -1;
    while (d + 2 <= end && d + 2 + d[1] <= end) {
        const unsigned char *b = d + 2;
        int len = d[1];
        if (d[0] == 0x4D && len >= 5) {              /* short event: language, name, text */
            int name = b[3];
            if (4 + name < len && !ev->title[0]) {
                int text = b[4 + name];
                memcpy(ev->lang, b, 3);
                eit_text(b + 4, name, ev->title, sizeof(ev->title));
                if (5 + name + text <= len)
                    eit_text(b + 5 + name, text, ev->text, sizeof(ev->text));
            }
        } else if (d[0] == 0x4E && len >= 6) {       /* extended event: items (passed over), then more text */
            int items = b[4];
            if (5 + items < len) {
                int text = b[5 + items];
                if (6 + items + text <= len && text)
                    add_text(ev->text, sizeof(ev->text), b + 6 + items, text);
            }
        } else if (d[0] == 0x55 && len >= 4) {       /* parental rating: country, then age minus 3 */
            if (b[3] >= 1 && b[3] <= 15)
                ev->rating = b[3] + 3;
        } else if (d[0] == 0x54 && len >= 2 && ev->genre < 0)
            ev->genre = b[0];
        d += 2 + len;
    }
}

/* copies text into a shorter room without cutting a UTF-8 character in half */
static void copy_short(char *to, int room, const char *from)
{
    int n = (int)strlen(from);
    if (n > room - 1) {
        n = room - 1;
        while (n > 0 && ((unsigned char)from[n] & 0xC0) == 0x80)
            n--;
    }
    memcpy(to, from, (size_t)n);
    to[n] = 0;
}

/* a section of the schedule: several programmes of one service */
static void schedule_section(eit_t *e, const unsigned char *s, int n)
{
    unsigned service = (s[3] << 8) | s[4], ts = (s[8] << 8) | s[9];
    const unsigned char *p = s + 14, *end = s + n - 4;
    long long now = e->utc ? e->utc : e->rough_now;
    if (!e->sched_hours || !now || (e->sched_service && e->sched_service != service))
        return;
    e->sched_sections++;
    if (section_crc(s, n) != 0) {
        e->bad_sections++;
        return;
    }
    while (p + 12 <= end) {
        int dlen = ((p[10] & 15) << 8) | p[11], i, slot = -1;
        struct eit_event ev;
        if (p + 12 + dlen > end)
            break;
        read_event(&ev, p, dlen);
        p += 12 + dlen;
        if (!ev.start || ev.start + ev.duration <= now || ev.start > now + (long long)e->sched_hours * 3600)
            continue;                                /* over already, or further ahead than asked for */
        for (i = 0; i < e->sched_count; i++)
            if (e->sched[i].event_id == ev.event_id && e->sched[i].service_id == service && e->sched[i].ts_id == ts) {
                slot = i;
                break;
            }
        if (slot < 0 && e->sched_count < EIT_SCHED_MAX)
            slot = e->sched_count++;
        if (slot < 0) {                              /* full: reuse one that is over, else the furthest ahead */
            int far = 0;
            for (i = 0; i < e->sched_count; i++) {
                if (e->sched[i].start + e->sched[i].duration <= now) {
                    far = i;
                    break;
                }
                if (e->sched[i].start > e->sched[far].start)
                    far = i;
            }
            e->sched_dropped++;
            if (e->sched[far].start + e->sched[far].duration > now && e->sched[far].start <= ev.start)
                continue;                            /* the new one is the furthest: it is the one dropped */
            slot = far;
        }
        e->sched[slot].service_id = service;
        e->sched[slot].ts_id = ts;
        e->sched[slot].event_id = ev.event_id;
        e->sched[slot].start = ev.start;
        e->sched[slot].duration = ev.duration;
        e->sched[slot].rating = ev.rating;
        copy_short(e->sched[slot].title, EIT_SCHED_TITLE, ev.title);
        copy_short(e->sched[slot].text, EIT_SCHED_TEXT, ev.text);
    }
}

static void events_section(eit_t *e, const unsigned char *s, int n)
{
    struct eit_service *sv;
    const unsigned char *p, *end;
    int which;
    if (s[0] >= 0x50 && s[0] <= 0x6F && n >= 18 && (s[5] & 1)) {    /* the schedule, this stream's (0x5x) or another's (0x6x) */
        schedule_section(e, s, n);
        return;
    }
    if (s[0] != 0x4E || n < 18 || !(s[5] & 1))       /* present/following for this stream, and in force now */
        return;
    e->sections++;
    if (section_crc(s, n) != 0) {
        e->bad_sections++;
        return;
    }
    which = s[6];                                    /* section 0 = present, 1 = following */
    if (which > 1)
        return;
    sv = service_for(e, (s[3] << 8) | s[4], 1);
    if (!sv)
        return;
    sv->ts_id = (s[8] << 8) | s[9];
    sv->network_id = (s[10] << 8) | s[11];
    p = s + 14;
    end = s + n - 4;
    if (p + 12 <= end) {
        int dlen = ((p[10] & 15) << 8) | p[11];
        if (p + 12 + dlen <= end) {
            read_event(&sv->ev[which], p, dlen);
            sv->have[which] = 1;
            if (which == 0 && sv->ev[0].running == 4 && sv->ev[0].start > e->rough_now)
                e->rough_now = sv->ev[0].start;
            return;
        }
    }
    sv->have[which] = 0;                             /* an empty section: nothing is on, or nothing follows */
}

static void clock_section(eit_t *e, const unsigned char *s, int n)
{
    if ((s[0] != 0x70 && s[0] != 0x73) || n < 8)
        return;
    if (s[0] == 0x73) {                              /* with the local time offset */
        const unsigned char *d = s + 10, *end = s + n - 4;
        if (section_crc(s, n) != 0)
            return;
        while (d + 2 <= end && d + 2 + d[1] <= end) {
            if (d[0] == 0x58 && d[1] >= 13) {
                const unsigned char *b = d + 2;
                int off = bcd(b[4]) * 3600 + bcd(b[5]) * 60;
                long long change = dvb_time(b + 6);
                int next = bcd(b[11]) * 3600 + bcd(b[12]) * 60;
                if (change && dvb_time(s + 3) >= change)
                    off = next;
                e->local_offset = (b[3] & 1) ? -off : off;
                e->have_offset = 1;
                memcpy(e->country, b, 3);
                e->country[3] = 0;
            }
            d += 2 + d[1];
        }
    }
    e->utc = dvb_time(s + 3);
}

/* ---- sections out of transport packets ---- */
static void section_bytes(eit_t *e, struct eit_section_buffer *b, const unsigned char *d, int n, int is_clock)
{
    while (n > 0) {
        int take = n;
        if (!b->on) {
            if (d[0] == 0xFF)                        /* padding to the end of the packet */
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
            if (is_clock)
                clock_section(e, b->buf, b->need);
            else
                events_section(e, b->buf, b->need);
            b->on = 0;
        }
    }
}

void eit_init(eit_t *e)
{
    memset(e, 0, sizeof(*e));
    e->events.cc = e->clock.cc = -1;
}

void eit_feed(eit_t *e, const unsigned char *p)
{
    struct eit_section_buffer *b;
    unsigned pid;
    int off = 4, cc, is_clock;
    if (p[0] != 0x47 || (p[1] & 0x80))               /* not a packet, or marked as damaged */
        return;
    pid = ((p[1] & 0x1F) << 8) | p[2];
    if (pid != PID_EIT && pid != PID_TDT)
        return;
    if (!(p[3] & 0x10))                              /* no payload */
        return;
    is_clock = pid == PID_TDT;
    b = is_clock ? &e->clock : &e->events;
    if (p[3] & 0x20)
        off += 1 + p[4];
    if (off >= 188)
        return;
    cc = p[3] & 15;
    if (b->cc >= 0 && cc != ((b->cc + 1) & 15)) {
        if (cc == b->cc)                             /* the same packet twice */
            return;
        b->on = 0;                                   /* packets were lost: drop the half-built section */
    }
    b->cc = cc;
    if (p[1] & 0x40) {                               /* a section starts in this packet */
        int ptr = p[off];
        if (off + 1 + ptr > 188) {
            b->on = 0;
            return;
        }
        if (b->on)
            section_bytes(e, b, p + off + 1, ptr, is_clock);
        b->on = 0;
        section_bytes(e, b, p + off + 1 + ptr, 188 - off - 1 - ptr, is_clock);
    } else if (b->on)
        section_bytes(e, b, p + off, 188 - off, is_clock);
}

void eit_feed_many(eit_t *e, const unsigned char *packets, size_t bytes)
{
    size_t i;
    for (i = 0; i + 188 <= bytes; i += 188)
        eit_feed(e, packets + i);
}

const struct eit_event *eit_get(const eit_t *e, unsigned service_id, int which)
{
    int i;
    if (which < 0 || which > 1)
        return NULL;
    for (i = 0; i < e->services; i++)
        if (e->service[i].service_id == service_id)
            return e->service[i].have[which] ? &e->service[i].ev[which] : NULL;
    return NULL;
}

void eit_schedule_want(eit_t *e, unsigned service_id, long hours)
{
    if (service_id != e->sched_service)
        e->sched_count = 0;
    e->sched_service = service_id;
    e->sched_hours = hours;
}

int eit_schedule(const eit_t *e, unsigned service_id, long long from, long long to,
                 const struct eit_sched_event **out, int max)
{
    int i, n = 0, k;
    for (i = 0; i < e->sched_count; i++) {
        const struct eit_sched_event *v = &e->sched[i];
        if (v->service_id != service_id || v->start + v->duration <= from || v->start >= to)
            continue;
        /* put in its place by start time; when there are more than `max` the latest fall off the end */
        for (k = n; k > 0 && out[k - 1]->start > v->start; k--)
            if (k < max)
                out[k] = out[k - 1];
        if (k < max) {
            out[k] = v;
            if (n < max)
                n++;
        }
    }
    return n;
}

/* ---- JSON ---- */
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

static int json_event(char *out, size_t room, size_t at, const struct eit_event *ev)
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
    at += (size_t)sprintf(out + at, ",\"start\":%lld,\"duration\":%u,\"rating\":%d}", ev->start, ev->duration, ev->rating);
    return (int)at;
}

int eit_json(const eit_t *e, unsigned service_id, char *out, size_t room)
{
    size_t at;
    int r;
    if (room < 64) return -1;
    at = (size_t)sprintf(out, "{\"service\":%u,\"now\":", service_id);
    r = json_event(out, room, at, eit_get(e, service_id, 0));
    if (r < 0 || (size_t)r + 10 >= room) return -1;
    at = (size_t)r;
    memcpy(out + at, ",\"next\":", 8);
    r = json_event(out, room, at + 8, eit_get(e, service_id, 1));
    if (r < 0 || (size_t)r + 2 >= room) return -1;
    at = (size_t)r;
    out[at++] = '}';
    out[at] = 0;
    return (int)at;
}

int eit_schedule_json(const eit_t *e, unsigned service_id, long long from, long long to, char *out, size_t room)
{
    const struct eit_sched_event *list[EIT_SCHED_MAX];
    int n = eit_schedule(e, service_id, from, to, list, EIT_SCHED_MAX), i, r;
    size_t at;
    if (room < 64)
        return -1;
    at = (size_t)sprintf(out, "{\"service\":%u,\"events\":[", service_id);
    for (i = 0; i < n; i++) {
        if (at + 16 >= room) return -1;
        if (i)
            out[at++] = ',';
        memcpy(out + at, "{\"title\":", 9);
        r = json_string(out, room, at + 9, list[i]->title);
        if (r < 0 || (size_t)r + 10 >= room) return -1;
        at = (size_t)r;
        memcpy(out + at, ",\"text\":", 8);
        r = json_string(out, room, at + 8, list[i]->text);
        if (r < 0 || (size_t)r + 96 >= room) return -1;
        at = (size_t)r;
        at += (size_t)sprintf(out + at, ",\"start\":%lld,\"duration\":%u,\"rating\":%d}", list[i]->start, list[i]->duration, list[i]->rating);
    }
    if (at + 3 >= room) return -1;
    out[at++] = ']';
    out[at++] = '}';
    out[at] = 0;
    return (int)at;
}
