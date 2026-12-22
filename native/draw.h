/* Drawing for the native app: one 1920x1080 picture in memory, boxes with round corners, and lettering
 * from the file make_font.py makes. Colours are 0xAARRGGBB. Inside, pixels are premultiplied. */
#ifndef DRAW_H
#define DRAW_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 1920
#define H 1080
static uint32_t canvas[W * H];
struct box { int x0, y0, x1, y1; };
static struct box drawn;                        /* what has been drawn on since the last clear */

enum font { F24, F28, F32, F40, F90, B26, B64, M34, M56, FONTS };
struct letter { uint16_t code; int16_t left, top; uint16_t w, h, adv; uint32_t at; };
static struct { int ascent, line, n; struct letter *l; } fonts[FONTS];
static unsigned char *font_file;
static long font_size;
static const unsigned char *font_bits;

static unsigned rd16(const unsigned char *p) { return p[0] | p[1] << 8; }

static int font_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    long at = 6;
    int i, k;
    if (!f) return -1;
    fseek(f, 0, SEEK_END); font_size = ftell(f); rewind(f);
    if (font_size < 6 || !(font_file = malloc(font_size)) || fread(font_file, 1, font_size, f) != (size_t)font_size) { fclose(f); return -1; }
    fclose(f);
    if (memcmp(font_file, "LTF1", 4) || rd16(font_file + 4) != FONTS) return -1;
    for (i = 0; i < FONTS; i++) {
        const unsigned char *p = font_file + at;
        if (at + 6 > font_size) return -1;
        fonts[i].ascent = rd16(p); fonts[i].line = rd16(p + 2); fonts[i].n = rd16(p + 4);
        at += 6;
        if (at + fonts[i].n * 16L > font_size) return -1;
        fonts[i].l = malloc(fonts[i].n * sizeof(struct letter));
        if (!fonts[i].l) return -1;
        for (k = 0; k < fonts[i].n; k++, at += 16) {
            struct letter *l = &fonts[i].l[k];
            p = font_file + at;
            l->code = rd16(p); l->left = (int16_t)rd16(p + 2); l->top = (int16_t)rd16(p + 4);
            l->w = rd16(p + 6); l->h = rd16(p + 8); l->adv = rd16(p + 10);
            l->at = rd16(p + 12) | (uint32_t)rd16(p + 14) << 16;
        }
    }
    font_bits = font_file + at;
    for (i = 0; i < FONTS; i++)
        for (k = 0; k < fonts[i].n; k++)
            if (at + (long)fonts[i].l[k].at + (long)fonts[i].l[k].w * fonts[i].l[k].h > font_size) return -1;
    return 0;
}

static const struct letter *letter_of(int f, unsigned code)
{
    int lo = 0, hi = fonts[f].n - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (fonts[f].l[m].code == code) return &fonts[f].l[m];
        if (fonts[f].l[m].code < code) lo = m + 1; else hi = m - 1;
    }
    return code == '?' ? NULL : letter_of(f, '?');
}

/* the next letter of UTF-8 text; a broken sequence comes out as one '?' a byte */
static unsigned utf8_next(const char **s)
{
    const unsigned char *p = (const unsigned char *)*s;
    unsigned c = p[0];
    int more = c >= 0xf0 && c < 0xf8 ? 3 : c >= 0xe0 && c < 0xf0 ? 2 : c >= 0xc0 && c < 0xe0 ? 1 : 0, i;
    if (c < 0x80) { *s += 1; return c; }
    if (!more) { *s += 1; return '?'; }
    c &= 0x3f >> more;
    for (i = 1; i <= more; i++) {
        if ((p[i] & 0xc0) != 0x80) { *s += 1; return '?'; }
        c = c << 6 | (p[i] & 0x3f);
    }
    *s += more + 1;
    return c > 0xffff ? '?' : c;
}

static void mark(int x0, int y0, int x1, int y1)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > W) x1 = W;
    if (y1 > H) y1 = H;
    if (x0 >= x1 || y0 >= y1) return;
    if (drawn.x1 <= drawn.x0) { drawn.x0 = x0; drawn.y0 = y0; drawn.x1 = x1; drawn.y1 = y1; return; }
    if (x0 < drawn.x0) drawn.x0 = x0;
    if (y0 < drawn.y0) drawn.y0 = y0;
    if (x1 > drawn.x1) drawn.x1 = x1;
    if (y1 > drawn.y1) drawn.y1 = y1;
}

static void canvas_clear(void)
{
    int y;
    for (y = drawn.y0; y < drawn.y1; y++) memset(canvas + y * W + drawn.x0, 0, (drawn.x1 - drawn.x0) * 4);
    memset(&drawn, 0, sizeof(drawn));
}

static void black(void)
{
    int i;
    mark(0, 0, W, H);
    for (i = 0; i < W * H; i++) canvas[i] = 0xff000000;
}

static unsigned d255(unsigned v) { v += 128; return (v + (v >> 8)) >> 8; }

static void put(int x, int y, uint32_t c, unsigned cover)
{
    uint32_t *d = canvas + y * W + x, was = *d;
    unsigned a = d255((c >> 24) * cover), back = 255 - a;
    if (!a) return;
    *d = (a + d255((was >> 24) * back)) << 24 |
         (d255((c >> 16 & 255) * a) + d255((was >> 16 & 255) * back)) << 16 |
         (d255((c >> 8 & 255) * a) + d255((was >> 8 & 255) * back)) << 8 |
         (d255((c & 255) * a) + d255((was & 255) * back));
}

/* how much of a pixel lies inside a round corner, 0..255, by looking at 16 points in it */
static unsigned corner(int dx, int dy, int r)
{
    int i, k, in = 0, r8 = r * 8;
    for (i = 1; i < 8; i += 2)
        for (k = 1; k < 8; k += 2) {
            int x = dx * 8 + i, y = dy * 8 + k;
            in += x * x + y * y <= r8 * r8;
        }
    return in * 255 / 16;
}

static void box(int x, int y, int w, int h, int r, uint32_t c)
{
    int i, k;
    if (r * 2 > h) r = h / 2;
    if (r * 2 > w) r = w / 2;
    mark(x, y, x + w, y + h);
    for (k = y < 0 ? -y : 0; k < h && y + k < H; k++) {
        int dy = k < r ? r - 1 - k : k >= h - r ? k - (h - r) : -1;
        for (i = x < 0 ? -x : 0; i < w && x + i < W; i++) {
            int dx = i < r ? r - 1 - i : i >= w - r ? i - (w - r) : -1;
            put(x + i, y + k, c, dy >= 0 && dx >= 0 ? corner(dx, dy, r) : 255);
        }
    }
}

static int text_width(int f, const char *s)
{
    int w = 0;
    while (*s) { const struct letter *l = letter_of(f, utf8_next(&s)); if (l) w += l->adv; }
    return (w + 15) / 16;
}

/* Draws text with its top left at x, y, in at most `room` pixels (0: no limit), cut short with dots.
 * Returns the x where it ended. */
static int text(int f, int x, int y, uint32_t c, int room, const char *s)
{
    int cut = room > 0 && text_width(f, s) > room, pen = x * 16, limit = 0, i, k;
    if (cut) limit = (x + room - text_width(f, "\xe2\x80\xa6")) * 16;
    while (*s) {
        const struct letter *l = letter_of(f, utf8_next(&s));
        const unsigned char *b;
        int px, py;
        if (!l) continue;
        if (cut && pen + l->adv > limit) { s = "\xe2\x80\xa6"; cut = 0; continue; }
        px = (pen + 8) / 16 + l->left; py = y + l->top; b = font_bits + l->at;
        mark(px, py, px + l->w, py + l->h);
        for (k = 0; k < l->h; k++)
            for (i = 0; i < l->w; i++)
                if (b[k * l->w + i] && px + i >= 0 && px + i < W && py + k >= 0 && py + k < H)
                    put(px + i, py + k, c, b[k * l->w + i]);
        pen += l->adv;
    }
    return (pen + 15) / 16;
}

static void text_middle(int f, int x, int y, int w, uint32_t c, const char *s)
{
    int t = text_width(f, s);
    text(f, t < w ? x + (w - t) / 2 : x, y, c, w, s);
}

/* Text broken over lines at spaces. Draws at most `lines` (nothing if draw is 0); returns how many it took. */
static int text_lines(int f, int x, int y, int w, int step, int lines, uint32_t c, const char *s, int middle, int draw)
{
    char line[512];
    int n = 0;
    while (*s == ' ') s++;
    while (*s && n < lines) {
        const char *p = s, *good = NULL;
        while (*p) {
            const char *q = p;
            int len;
            while (*q == ' ') q++;
            while (*q && *q != ' ') q++;
            len = (int)(q - s);
            if (len >= (int)sizeof(line)) break;
            memcpy(line, s, len); line[len] = 0;
            if (good && text_width(f, line) > w) break;
            good = p = q;
        }
        if (!good) break;
        if (n == lines - 1) snprintf(line, sizeof(line), "%s", s);      /* the last line takes the rest, cut short */
        else { memcpy(line, s, good - s); line[good - s] = 0; }
        if (draw) { if (middle) text_middle(f, x, y + n * step, w, c, line); else text(f, x, y + n * step, c, w, line); }
        n++;
        s = good;
        while (*s == ' ') s++;
    }
    return n;
}
#endif
