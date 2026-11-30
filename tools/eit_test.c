/* Test program for relay/eit.c: reads a transport stream recording and prints the present and following
 * programme of every service found in it (or of one service).
 *
 *   eit_test recording.ts [service number] [json]
 *
 * The recording must hold packet number 0x12, which an HDHomeRun gives only for a whole frequency:
 *   curl -o mux.ts "http://<HDHomeRun>:5004/auto/ch<frequency in Hz>?duration=8"
 * (the frequency is in http://<HDHomeRun>/lineup.json?tuning). Builds on the PC:
 *   zig cc -O2 -Wall -o eit_test tools/eit_test.c relay/eit.c
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../relay/eit.h"

static eit_t e;

static void show(const char *label, const struct eit_event *ev, int offset)
{
    time_t t;
    struct tm *tm;
    char when[32] = "?";
    if (!ev) {
        printf("    %-5s (nothing)\n", label);
        return;
    }
    t = (time_t)(ev->start + offset);
    tm = gmtime(&t);
    if (tm)
        strftime(when, sizeof(when), "%a %H:%M", tm);
    printf("    %-5s %s, %u min%s%s  \"%s\"\n", label, when, ev->duration / 60, ev->running == 4 ? ", running" : "",
           ev->rating ? ", rated" : "", ev->title);
    if (ev->rating)
        printf("          minimum age %d\n", ev->rating);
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
    int json = argc > 3 && !strcmp(argv[3], "json"), i, offset;

    if (argc < 2) {
        fprintf(stderr, "usage: %s recording.ts [service number] [json]\n", argv[0]);
        return 2;
    }
    f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 1;
    }
    /* find where the packets start: three 0x47 bytes, 188 apart */
    if (fread(probe, 1, sizeof(probe), f) == sizeof(probe))
        for (start = 0; start < 188; start++)
            if (probe[start] == 0x47 && probe[start + 188] == 0x47 && probe[start + 376] == 0x47)
                break;
    if (start >= 188) {
        fprintf(stderr, "this does not look like a transport stream\n");
        return 1;
    }
    fseek(f, start, SEEK_SET);
    eit_init(&e);
    while ((n = fread(buf, 1, sizeof(buf), f)) >= 188)
        eit_feed_many(&e, buf, n);
    fclose(f);

    if (json) {
        static char out[4096];
        for (i = 0; i < e.services; i++)
            if (!only || e.service[i].service_id == only) {
                if (eit_json(&e, e.service[i].service_id, out, sizeof(out)) < 0)
                    printf("(too long for the buffer)\n");
                else
                    printf("%s\n", out);
            }
        return 0;
    }
    offset = e.have_offset ? e.local_offset : 0;
    printf("%lu sections read, %lu damaged; %d services\n", e.sections, e.bad_sections, e.services);
    if (e.utc) {
        time_t t = (time_t)e.utc;
        char when[40] = "?";
        struct tm *tm = gmtime(&t);
        if (tm)
            strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", tm);
        printf("broadcast clock: %s UTC", when);
        if (e.have_offset)
            printf("; local time is UTC%+d:%02d (%s)", e.local_offset / 3600, abs(e.local_offset) % 3600 / 60, e.country);
        printf("\n");
    } else
        printf("no broadcast clock in this recording\n");
    printf("times below are %s\n", e.have_offset ? "local, by the broadcast's own offset" : "UTC");
    for (i = 0; i < e.services; i++) {
        const struct eit_service *s = &e.service[i];
        if (only && s->service_id != only)
            continue;
        printf("service %u (stream %u, network %u)\n", s->service_id, s->ts_id, s->network_id);
        show("now", eit_get(&e, s->service_id, 0), offset);
        show("next", eit_get(&e, s->service_id, 1), offset);
    }
    if (!e.services)
        printf("no programme information found: is this a whole-frequency recording?\n");
    return 0;
}
