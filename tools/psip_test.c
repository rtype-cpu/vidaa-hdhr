/* Test program for relay/psip.c: reads a recording of a whole North American (ATSC) broadcast frequency
 * and prints each channel with the programme on now and the next one.
 *
 *   psip_test recording.ts [programme number] [json]
 *
 * Builds on the PC:
 *   bash tools/hostcc -O2 -Wall -o psip_test tools/psip_test.c relay/psip.c
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../relay/psip.h"

static psip_t p;

static void show(const char *label, const struct psip_event *ev)
{
    time_t t;
    struct tm *tm;
    char when[32] = "?";
    if (!ev) {
        printf("    %-5s (nothing)\n", label);
        return;
    }
    t = (time_t)ev->start;
    tm = gmtime(&t);
    if (tm)
        strftime(when, sizeof(when), "%a %H:%M", tm);
    printf("    %-5s %s UTC, %u min  \"%s\"\n", label, when, ev->duration / 60, ev->title);
    if (ev->text[0])
        printf("          %s\n", ev->text);
}

int main(int argc, char **argv)
{
    static unsigned char buf[188 * 512];
    unsigned char probe[188 * 3];
    FILE *f;
    size_t n;
    long start = 0;
    unsigned only = argc > 2 ? (unsigned)atoi(argv[2]) : 0;
    int json = argc > 3 && !strcmp(argv[3], "json"), i;

    if (argc < 2) {
        fprintf(stderr, "usage: %s recording.ts [programme number] [json]\n", argv[0]);
        return 2;
    }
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
    psip_init(&p);
    while ((n = fread(buf, 1, sizeof(buf), f)) >= 188)
        psip_feed_many(&p, buf, n);
    fclose(f);

    if (json) {
        static char out[4096];
        for (i = 0; i < p.channels; i++)
            if (!only || p.channel[i].program == only) {
                if (psip_json(&p, p.channel[i].program, out, sizeof(out)) < 0)
                    printf("(too long for the buffer)\n");
                else
                    printf("%s\n", out);
            }
        return 0;
    }
    printf("%lu sections read, %lu damaged, %lu strings in the compressed form (not read); %d channels\n",
           p.sections, p.bad_sections, p.packed_text, p.channels);
    if (p.utc) {
        time_t t = (time_t)p.utc;
        char when[40] = "?";
        struct tm *tm = gmtime(&t);
        if (tm)
            strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", tm);
        printf("broadcast clock: %s UTC (its GPS clock is %d s ahead)\n", when, p.gps_offset);
    } else
        printf("no broadcast clock in this recording\n");
    for (i = 0; i < p.channels; i++) {
        const struct psip_channel *c = &p.channel[i];
        if (only && c->program != only)
            continue;
        printf("%u.%u %s (programme %u, %d listed)\n", c->major, c->minor, c->name, c->program, c->events);
        show("now", psip_get(&p, c->program, 0));
        show("next", psip_get(&p, c->program, 1));
    }
    if (!p.channels)
        printf("no channel table found: is this a whole-frequency recording of an ATSC broadcast?\n");
    return 0;
}
