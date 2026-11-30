/* Test program for the schedule part of relay/eit.c: how far ahead does a broadcast's schedule reach,
 * and how long must the stream be read to have it?
 *
 *   eit_sched_test <frequency>.ts [hours to keep, default 24] [service number, default every service]
 *   eit_sched_test <frequency>.ts 12 549 list        also prints that service's programmes
 *   eit_sched_test <frequency>.ts 12 549 json        the same as the relay would pass it on
 *
 * The recording is made by tools/eit_capture.py, which also writes <frequency>.idx: how many bytes had
 * arrived after each second. With that beside the recording, the packets are fed a second at a time
 * and the program says after how many seconds each service's schedule reached 3, 6, 12 and 24 hours
 * without a gap. Without it the whole recording is fed at once.
 *
 * Builds on the PC:  bash tools/hostcc -O2 -Wall -o eit_sched_test tools/eit_sched_test.c relay/eit.c
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../relay/eit.h"

static eit_t e;

/* how many seconds ahead of `now` the service's schedule runs without a gap of more than a minute */
static long long reach(unsigned service, long long now, int *count)
{
    static const struct eit_sched_event *list[EIT_SCHED_MAX];
    int n = eit_schedule(&e, service, now, now + 8 * 86400ll, list, EIT_SCHED_MAX), i;
    long long end = now;
    *count = n;
    for (i = 0; i < n; i++) {
        if (list[i]->start > end + 60)
            break;
        if (list[i]->start + list[i]->duration > end)
            end = list[i]->start + list[i]->duration;
    }
    return end - now;
}

int main(int argc, char **argv)
{
    static unsigned char buf[188 * 2048];
    static long marks[4096];
    static int reached[EIT_MAX_SERVICES][4];
    static const int steps[4] = { 3, 6, 12, 24 };
    char idx[512];
    FILE *f, *fi;
    long hours = argc > 2 ? atol(argv[2]) : 24, fed = 0;
    unsigned only = argc > 3 ? (unsigned)atoi(argv[3]) : 0;
    const char *mode = argc > 4 ? argv[4] : "";
    int nmarks = 0, sec, i, k;
    long long now;

    if (argc < 2) {
        fprintf(stderr, "usage: %s <frequency>.ts [hours] [service] [list|json]\n", argv[0]);
        return 2;
    }
    f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 1;
    }
    snprintf(idx, sizeof(idx), "%s", argv[1]);
    if (strlen(idx) > 3)
        strcpy(idx + strlen(idx) - 3, ".idx");
    fi = fopen(idx, "r");
    if (fi) {
        char line[128];
        long s, b;
        while (fgets(line, sizeof(line), fi) && nmarks < 4096)
            if (sscanf(line, "%ld %ld", &s, &b) == 2)
                marks[nmarks++] = b;
        fclose(fi);
    }
    eit_init(&e);
    eit_schedule_want(&e, only, hours);
    for (sec = 0; ; sec++) {
        long want = sec < nmarks ? marks[sec] : -1, done = 0;
        for (;;) {
            size_t chunk = sizeof(buf), n;
            if (want >= 0 && (long)chunk > want - fed)
                chunk = (size_t)(want - fed);
            chunk -= chunk % 188;
            if (!chunk)
                break;
            n = fread(buf, 1, chunk, f);
            if (n < 188) {
                done = 1;
                break;
            }
            eit_feed_many(&e, buf, n);
            fed += (long)n;
        }
        now = e.utc ? e.utc : e.rough_now;
        for (i = 0; i < e.services && now; i++) {
            int count;
            long long r = reach(e.service[i].service_id, now, &count);
            for (k = 0; k < 4; k++)
                if (!reached[i][k] && r >= steps[k] * 3600ll - 300)
                    reached[i][k] = sec + 1;
        }
        if (done || want < 0)
            break;
    }
    fclose(f);
    now = e.utc ? e.utc : e.rough_now;
    if (!strcmp(mode, "json")) {
        static char out[400000];
        if (eit_schedule_json(&e, only, now, now + hours * 3600ll, out, sizeof(out)) < 0)
            printf("(too long for the buffer)\n");
        else
            printf("%s\n", out);
        return 0;
    }
    printf("%s: %ld bytes fed over %d s; %lu now/next sections, %lu schedule sections, %lu damaged; %d programmes kept, %lu dropped for room\n",
           argv[1], fed, nmarks ? sec + 1 : 0, e.sections, e.sched_sections, e.bad_sections, e.sched_count, e.sched_dropped);
    printf("service  programmes  reaches ahead   seconds of reading until it reached 3 h / 6 h / 12 h / 24 h  (now: title)\n");
    for (i = 0; i < e.services; i++) {
        const struct eit_event *p = eit_get(&e, e.service[i].service_id, 0);
        int count;
        long long r = reach(e.service[i].service_id, now, &count);
        if (only && e.service[i].service_id != only)
            continue;
        printf("%7u  %10d  %8.1f h      ", e.service[i].service_id, count, (double)r / 3600.0);
        for (k = 0; k < 4; k++)
            if (reached[i][k])
                printf("%5d", reached[i][k]);
            else
                printf("    -");
        printf("   %.40s\n", p ? p->title : "");
    }
    if (!strcmp(mode, "list") && only) {
        static const struct eit_sched_event *list[EIT_SCHED_MAX];
        int n = eit_schedule(&e, only, now, now + hours * 3600ll, list, EIT_SCHED_MAX);
        for (i = 0; i < n; i++) {
            time_t t = (time_t)list[i]->start;
            struct tm *tm = gmtime(&t);
            char when[32] = "?";
            if (tm)
                strftime(when, sizeof(when), "%a %H:%M", tm);
            printf("  %s UTC %4u min  %s\n", when, list[i]->duration / 60, list[i]->title);
        }
    }
    return 0;
}
