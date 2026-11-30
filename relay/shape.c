/* Picture shape from the video stream. See shape.h.
 *
 * Standards followed: ISO/IEC 13818-1 (tables, PES packets), ISO/IEC 13818-2 (the MPEG-2 sequence header
 * and its extension), ITU-T H.264 (the sequence parameter set and its usability information), and
 * ETSI TS 101 154 annex B (the active format description, carried as user data marked "DTG1").
 *
 * Only the first 2 KB of each video packet is looked at: the headers that say these things come at the
 * start of a picture, before its data.
 */
#include "shape.h"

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

/* ---- reading bits ---- */
struct bits {
    const unsigned char *p;
    int n, at;                                      /* bytes; position in bits */
    int bad;
};

static unsigned get(struct bits *b, int count)
{
    unsigned v = 0;
    while (count-- > 0) {
        if (b->at >= b->n * 8) {
            b->bad = 1;
            return 0;
        }
        v = (v << 1) | ((b->p[b->at >> 3] >> (7 - (b->at & 7))) & 1);
        b->at++;
    }
    return v;
}

static unsigned get_ue(struct bits *b)                 /* H.264's variable-length number */
{
    int zeros = 0;
    while (!b->bad && get(b, 1) == 0)
        if (++zeros > 31) {
            b->bad = 1;
            return 0;
        }
    return zeros ? ((1u << zeros) - 1 + get(b, zeros)) : 0;
}

static int get_se(struct bits *b)
{
    unsigned v = get_ue(b);
    return (v & 1) ? (int)((v + 1) / 2) : -(int)(v / 2);
}

/* the picture as a whole, from its size and the shape of a pixel */
static int whole_shape(int w, int h, int pw, int ph)
{
    long long a, b;
    if (w <= 0 || h <= 0 || pw <= 0 || ph <= 0)
        return 0;
    a = (long long)w * pw * 100;
    b = (long long)h * ph;
    return a / b < 155 ? 43 : 169;                  /* 4:3 is 1.33, 16:9 is 1.78; broadcast SD pixels are a little off true */
}

/* ---- MPEG-2 ---- */
static void mpeg2_sequence(shape_t *s, const unsigned char *p, int n)
{
    static const int rate[9][2] = { { 0, 0 }, { 24000, 1001 }, { 24, 1 }, { 25, 1 }, { 30000, 1001 }, { 30, 1 }, { 50, 1 }, { 60000, 1001 }, { 60, 1 } };
    struct shape_info *i = &s->now;
    int aspect, code;
    if (n < 8)
        return;
    i->codec = 2;
    i->width = (p[0] << 4) | (p[1] >> 4);
    i->height = ((p[1] & 15) << 8) | p[2];
    aspect = p[3] >> 4;
    code = p[3] & 15;
    i->rate_num = code <= 8 ? rate[code][0] : 0;
    i->rate_den = code <= 8 ? rate[code][1] : 0;
    /* MPEG-2 states the shape of the whole picture, not of a pixel: 1 = square pixels, 2 = 4:3, 3 = 16:9, 4 = 2.21:1 */
    i->pixel_w = i->pixel_h = 0;
    if (aspect == 1) {
        i->pixel_w = i->pixel_h = 1;
        i->shape = whole_shape(i->width, i->height, 1, 1);
    } else if (aspect == 2) {
        i->pixel_w = i->height * 4;
        i->pixel_h = i->width * 3;
        i->shape = 43;
    } else if (aspect == 3 || aspect == 4) {
        i->pixel_w = i->height * 16;
        i->pixel_h = i->width * 9;
        i->shape = 169;
    } else
        i->shape = 0;
    if (i->pixel_w > 0 && i->pixel_h > 0) {         /* in lowest terms: 720x576 at 16:9 comes to 64:45 */
        int a = i->pixel_w, b = i->pixel_h;
        while (b) {
            int t = a % b;
            a = b;
            b = t;
        }
        i->pixel_w /= a;
        i->pixel_h /= a;
    }
    if (i->interlaced < 0)
        i->interlaced = 1;                          /* until a sequence extension says whole frames only */
    s->have = 1;
}

/* ---- H.264 ---- */
static void skip_scaling_list(struct bits *b, int size)
{
    int last = 8, next = 8, j;
    for (j = 0; j < size && !b->bad; j++) {
        if (next)
            next = (last + get_se(b) + 256) % 256;
        last = next ? next : last;
    }
}

static void h264_sps(shape_t *s, const unsigned char *raw, int n)
{
    static const int sar[17][2] = { { 0, 0 }, { 1, 1 }, { 12, 11 }, { 10, 11 }, { 16, 11 }, { 40, 33 }, { 24, 11 }, { 20, 11 }, { 32, 11 },
                                    { 80, 33 }, { 18, 11 }, { 15, 11 }, { 64, 33 }, { 160, 99 }, { 4, 3 }, { 3, 2 }, { 2, 1 } };
    unsigned char clean[256];
    struct shape_info i;
    struct bits b;
    int k, len = 0, zeros = 0, profile, frame_only, w_mbs, h_units, poc;
    /* inside a NAL unit, a byte 3 after two zero bytes is padding put in so that no start code appears */
    for (k = 0; k < n && len < (int)sizeof(clean); k++) {
        if (zeros >= 2 && raw[k] == 3) {
            zeros = 0;
            continue;
        }
        zeros = raw[k] == 0 ? zeros + 1 : 0;
        clean[len++] = raw[k];
    }
    b.p = clean; b.n = len; b.at = 0; b.bad = 0;
    i = s->now;
    i.codec = 264;
    profile = (int)get(&b, 8);
    get(&b, 16);
    get_ue(&b);
    if (profile == 100 || profile == 110 || profile == 122 || profile == 244 || profile == 44 || profile == 83 ||
        profile == 86 || profile == 118 || profile == 128 || profile == 138 || profile == 139 || profile == 134 || profile == 135) {
        unsigned chroma = get_ue(&b);
        if (chroma == 3)
            get(&b, 1);
        get_ue(&b);
        get_ue(&b);
        get(&b, 1);
        if (get(&b, 1)) {                           /* scaling lists */
            int lists = chroma == 3 ? 12 : 8;
            for (k = 0; k < lists; k++)
                if (get(&b, 1))
                    skip_scaling_list(&b, k < 6 ? 16 : 64);
        }
    }
    get_ue(&b);
    poc = (int)get_ue(&b);
    if (poc == 0)
        get_ue(&b);
    else if (poc == 1) {
        unsigned cycle;
        get(&b, 1);
        get_se(&b);
        get_se(&b);
        cycle = get_ue(&b);
        for (k = 0; k < (int)cycle && k < 256 && !b.bad; k++)
            get_se(&b);
    }
    get_ue(&b);
    get(&b, 1);
    w_mbs = (int)get_ue(&b) + 1;
    h_units = (int)get_ue(&b) + 1;
    frame_only = (int)get(&b, 1);
    if (!frame_only)
        get(&b, 1);
    get(&b, 1);
    if (get(&b, 1)) {                               /* cropping: the size reported is the coded one */
        get_ue(&b); get_ue(&b); get_ue(&b); get_ue(&b);
    }
    if (b.bad || w_mbs > 1024 || h_units > 1024)
        return;
    i.width = w_mbs * 16;
    i.height = h_units * 16 * (frame_only ? 1 : 2);
    i.interlaced = !frame_only;
    i.pixel_w = i.pixel_h = 0;
    i.rate_num = i.rate_den = 0;
    if (get(&b, 1)) {                               /* usability information */
        if (get(&b, 1)) {
            unsigned idc = get(&b, 8);
            if (idc == 255) {
                i.pixel_w = (int)get(&b, 16);
                i.pixel_h = (int)get(&b, 16);
            } else if (idc <= 16) {
                i.pixel_w = sar[idc][0];
                i.pixel_h = sar[idc][1];
            }
        }
        if (get(&b, 1))
            get(&b, 1);
        if (get(&b, 1)) {
            get(&b, 4);
            if (get(&b, 1))
                get(&b, 24);
        }
        if (get(&b, 1)) {
            get_ue(&b);
            get_ue(&b);
        }
        if (get(&b, 1)) {                           /* timing: fields a second = time_scale / units_in_tick */
            unsigned units = get(&b, 32), scale = get(&b, 32);
            if (!b.bad && units && scale) {
                i.rate_num = (int)scale;
                i.rate_den = (int)units * 2;
                if (i.rate_num % 2 == 0) {
                    i.rate_num /= 2;
                    i.rate_den /= 2;
                }
            }
        }
    }
    /* 1080 lines are coded as 1088: the shape is worked out for the visible 1080 */
    i.shape = whole_shape(i.width, i.height == 1088 ? 1080 : i.height, i.pixel_w, i.pixel_h);
    s->now = i;
    s->have = 1;
}

/* ---- the start of one video packet: what its headers say ---- */
static void video_head(shape_t *s)
{
    const unsigned char *p = s->head;
    int n = s->head_len, at, k;
    if (n < 10 || p[0] || p[1] || p[2] != 1)
        return;
    at = 9 + p[8];                                  /* past the PES header */
    s->headers++;
    for (k = at; k + 4 < n; k++) {
        if (p[k] || p[k + 1] || p[k + 2] != 1)
            continue;
        if (s->stream_type == 2) {
            if (p[k + 3] == 0xB3)
                mpeg2_sequence(s, p + k + 4, n - k - 4);
            else if (p[k + 3] == 0xB5 && k + 6 < n && (p[k + 4] >> 4) == 1)   /* sequence extension: progressive_sequence */
                s->now.interlaced = !((p[k + 5] >> 3) & 1);
            else if (p[k + 3] == 0xB2 && k + 10 < n && !memcmp(p + k + 4, "DTG1", 4) && (p[k + 8] & 0x40))
                s->now.afd = p[k + 9] & 15;
        } else {
            int kind = p[k + 3] & 31, end = k + 4;
            while (end + 2 < n && !(p[end] == 0 && p[end + 1] == 0 && p[end + 2] <= 1))
                end++;
            if (end + 2 >= n)
                end = n;
            if (kind == 7)
                h264_sps(s, p + k + 4, end - k - 4);
            else if (kind == 6) {                   /* extra information: look for the active format, marked 0xB5 0x00 0x31 "DTG1" */
                int j;
                for (j = k + 4; j + 9 <= end; j++)
                    if (p[j] == 0xB5 && p[j + 1] == 0 && p[j + 2] == 0x31 && !memcmp(p + j + 3, "DTG1", 4) && (p[j + 7] & 0x40)) {
                        s->now.afd = p[j + 8] & 15;
                        break;
                    }
            }
            k = end - 1;
        }
    }
    if (s->have && (!s->sent_any || memcmp(&s->now, &s->sent, sizeof(s->now)))) {
        s->sent = s->now;
        s->sent_any = 1;
        if (s->callback)
            s->callback(s->user, &s->now);
    }
}

/* ---- the stream's tables: which packets hold this service's video ---- */
static void pat_section(shape_t *s, const unsigned char *t, int n)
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

static void pmt_section(shape_t *s, const unsigned char *t, int n)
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
            }
            s->video_pid = pid;
            s->stream_type = kind == 0x1B ? 0x1B : 2;
            return;
        }
        i += 5 + (((t[i + 3] & 15) << 8) | t[i + 4]);
    }
}

static void section_bytes(shape_t *s, struct shape_section_buffer *b, const unsigned char *d, int n, int is_pmt)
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

static void table_packet(shape_t *s, struct shape_section_buffer *b, const unsigned char *p, int off, int is_pmt)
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

void shape_init(shape_t *s, unsigned program, shape_callback callback, void *user)
{
    memset(s, 0, sizeof(*s));
    s->program = program;
    s->callback = callback;
    s->user = user;
    s->pat.cc = s->pmt.cc = s->cc = -1;
    s->now.afd = -1;
    s->now.interlaced = -1;
}

void shape_set_stream(shape_t *s, unsigned pid, int codec)
{
    s->fixed = 1;
    s->video_pid = pid;
    s->stream_type = codec == 2 ? 2 : 0x1B;
    s->collecting = 0;
    s->cc = -1;
}

void shape_feed(shape_t *s, const unsigned char *p)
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
    s->packets++;
    cc = p[3] & 15;
    if (s->cc >= 0 && cc != ((s->cc + 1) & 15) && cc != s->cc)
        s->collecting = 0;                          /* packets were lost: wait for the next picture's start */
    s->cc = cc;
    if (p[1] & 0x40) {                               /* a new picture starts: the last one's headers are complete enough */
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
    if (s->head_len == (int)sizeof(s->head)) {       /* enough of it: read the headers now, skip the rest */
        video_head(s);
        s->collecting = 0;
    }
}

void shape_feed_many(shape_t *s, const unsigned char *packets, size_t bytes)
{
    size_t i;
    for (i = 0; i + 188 <= bytes; i += 188)
        shape_feed(s, packets + i);
}

int shape_json(const struct shape_info *i, char *out, size_t room)
{
    if (room < 160)
        return -1;
    return sprintf(out, "{\"codec\":%d,\"width\":%d,\"height\":%d,\"pixel\":[%d,%d],\"shape\":%d,\"interlaced\":%d,\"rate\":[%d,%d],\"afd\":%d}",
                   i->codec, i->width, i->height, i->pixel_w, i->pixel_h, i->shape, i->interlaced, i->rate_num, i->rate_den, i->afd);
}
