/* Channel logos: a PNG file to pictures of the sizes the app draws. The reader is stb_image (public domain). */
#ifndef PICTURE_H
#define PICTURE_H
#include "draw.h"
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_THREAD_LOCALS
#define STBI_MAX_DIMENSIONS 2048
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "stb_image.h"
#pragma GCC diagnostic pop

enum { LOGO_LIST, LOGO_HEAD, LOGO_BANNER, LOGO_SIZES };
static const struct { int w, h, at; } LOGO[LOGO_SIZES] = { { 72, 54, 0 }, { 88, 66, 72 * 54 }, { 112, 84, 72 * 54 + 88 * 66 } };
#define LOGO_PIXELS (72 * 54 + 88 * 66 + 112 * 84)

/* the whole of the picture fitted into the middle of each size; premultiplied, as the canvas is */
static uint32_t *logo_read(const char *path)
{
    static const long MOST = 2 * 1024 * 1024;
    FILE *f = fopen(path, "rb");
    unsigned char *file = NULL, *px = NULL;
    uint32_t *out = NULL;
    long n;
    int w, h, had, s;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); n = ftell(f); rewind(f);
    if (n > 0 && n < MOST && (file = malloc(n)) && fread(file, 1, n, f) == (size_t)n) px = stbi_load_from_memory(file, (int)n, &w, &h, &had, 4);
    fclose(f);
    free(file);
    if (px && w > 0 && h > 0 && (out = calloc(LOGO_PIXELS, 4)))
        for (s = 0; s < LOGO_SIZES; s++) {
            int tw = LOGO[s].w, th = LOGO[s].h, x, y;
            if ((long)w * th > (long)h * tw) th = h * tw / w; else tw = w * th / h;
            if (tw < 1) tw = 1;
            if (th < 1) th = 1;
            for (y = 0; y < th; y++) for (x = 0; x < tw; x++) {
                int x0 = x * w / tw, x1 = (x + 1) * w / tw, y0 = y * h / th, y1 = (y + 1) * h / th, i, k;
                uint64_t a = 0, c[3] = { 0, 0, 0 }, count;
                if (x1 <= x0) x1 = x0 + 1;
                if (y1 <= y0) y1 = y0 + 1;
                for (k = y0; k < y1; k++) for (i = x0; i < x1; i++) {
                    unsigned char *p = px + ((size_t)k * w + i) * 4;
                    a += p[3]; c[0] += p[0] * p[3]; c[1] += p[1] * p[3]; c[2] += p[2] * p[3];
                }
                count = (uint64_t)(x1 - x0) * (y1 - y0);
                out[LOGO[s].at + (y + (LOGO[s].h - th) / 2) * LOGO[s].w + x + (LOGO[s].w - tw) / 2] =
                    (uint32_t)(a / count) << 24 | (uint32_t)(c[0] / 255 / count) << 16 | (uint32_t)(c[1] / 255 / count) << 8 | (uint32_t)(c[2] / 255 / count);
            }
        }
    stbi_image_free(px);
    return out;
}
static void logo_draw(const uint32_t *px, int size, int x, int y)
{
    int i, k, w = LOGO[size].w, h = LOGO[size].h;
    if (x < 0 || y < 0 || x + w > W || y + h > H) return;
    mark(x, y, x + w, y + h);
    for (k = 0; k < h; k++) for (i = 0; i < w; i++) {
        uint32_t s = px[LOGO[size].at + k * w + i], *d = &canvas[(y + k) * W + x + i], left = 255 - (s >> 24), v = 0;
        int sh;
        if (!s) continue;
        for (sh = 0; sh < 32; sh += 8) { uint32_t c = (s >> sh & 255) + ((*d >> sh & 255) * left + 127) / 255; v |= (c > 255 ? 255 : c) << sh; }
        *d = v;
    }
}
#endif
