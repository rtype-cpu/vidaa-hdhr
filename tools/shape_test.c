/* Test program for relay/shape.c: reads a transport stream recording and prints what its video stream
 * says about the shape of its pictures, each time that changes.
 *
 *   shape_test recording.ts [programme number, 0 = the first] [json]
 *
 * Builds on the PC:
 *   bash tools/hostcc -O2 -Wall -o shape_test tools/shape_test.c relay/shape.c
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../relay/shape.h"

static int as_json, changes;

static void got(void *user, const struct shape_info *i)
{
    (void)user;
    changes++;
    if (as_json) {
        char out[256];
        if (shape_json(i, out, sizeof(out)) >= 0)
            printf("%s\n", out);
        return;
    }
    printf("%s %dx%d", i->codec == 2 ? "MPEG-2" : "H.264", i->width, i->height);
    if (i->pixel_w)
        printf(", pixels %d:%d", i->pixel_w, i->pixel_h);
    printf(", picture %s", i->shape == 43 ? "4:3" : i->shape == 169 ? "16:9" : "shape not stated");
    printf(", %s", i->interlaced == 1 ? "may be interlaced" : i->interlaced == 0 ? "whole frames" : "interlacing not known");
    if (i->rate_num)
        printf(", %.3f frames a second", (double)i->rate_num / i->rate_den);
    if (i->afd >= 0)
        printf(", active format %d", i->afd);
    printf("\n");
}

int main(int argc, char **argv)
{
    static shape_t s;
    static unsigned char buf[188 * 512];
    unsigned char probe[188 * 3];
    FILE *f;
    size_t n;
    long start = 0;

    if (argc < 2) {
        fprintf(stderr, "usage: %s recording.ts [programme number] [json]\n", argv[0]);
        return 2;
    }
    as_json = argc > 3 && !strcmp(argv[3], "json");
    f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 1;
    }
    if (fread(probe, 1, sizeof(probe), f) == sizeof(probe))
        for (start = 0; start < 188; start++)
            if (probe[start] == 0x47 && probe[start + 188] == 0x47 && probe[start + 376] == 0x47)
                break;
    if (start >= 188) {
        fprintf(stderr, "this does not look like a transport stream\n");
        return 1;
    }
    fseek(f, start, SEEK_SET);
    shape_init(&s, argc > 2 ? (unsigned)atoi(argv[2]) : 0, got, NULL);
    while ((n = fread(buf, 1, sizeof(buf), f)) >= 188)
        shape_feed_many(&s, buf, n);
    fclose(f);
    if (!as_json)
        printf("video stream 0x%x: %lu packets, %lu picture starts read, %d report%s\n", s.video_pid, s.packets, s.headers, changes, changes == 1 ? "" : "s");
    return 0;
}
