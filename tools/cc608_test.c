/* Test program for relay/cc608.c: reads a transport stream recording and prints its closed captions
 * (North American CEA-608, first caption channel) as text, with the time, row, column and colour of each run.
 *
 *   cc608_test recording.ts [programme number, 0 = the first] [json]
 *
 * The recording must be of a broadcast that carries them (60-a-second countries); docs/captions.md
 * says where a public sample can be had.
 * Builds on the PC:
 *   zig cc -O2 -Wall -o cc608_test tools/cc608_test.c relay/cc608.c
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../relay/cc608.h"

static const char *colour_name[8] = { "white", "green", "blue", "cyan", "red", "yellow", "magenta", "white" };
static int as_json, shown;
static long long first_pts = -1;

static void got(void *user, const struct cc608_page *page)
{
    int i;
    (void)user;
    shown++;
    if (as_json) {
        static char out[8192];
        if (cc608_json(page, out, sizeof(out)) >= 0)
            printf("%s\n", out);
        return;
    }
    if (page->pts >= 0 && first_pts < 0)
        first_pts = page->pts;
    if (page->pts >= 0)
        printf("[%7.2f s] ", (double)((page->pts - first_pts) & 0x1FFFFFFFFll) / 90000.0);
    else
        printf("[   no time] ");
    if (!page->runs) {
        printf("(clear)\n");
        return;
    }
    for (i = 0; i < page->runs; i++)
        printf("%srow %2d col %2d %-7s%s \"%s\"\n", i ? "            " : "", page->run[i].row, page->run[i].col,
               colour_name[page->run[i].colour & 7], page->run[i].italic ? " ital" : "     ", page->run[i].text);
}

int main(int argc, char **argv)
{
    static cc608_t s;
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
    cc608_init(&s, argc > 2 ? (unsigned)atoi(argv[2]) : 0, got, NULL);
    while ((n = fread(buf, 1, sizeof(buf), f)) >= 188)
        cc608_feed_many(&s, buf, n);
    fclose(f);
    if (!as_json) {
        if (!s.video_pid)
            printf("no video stream found for this programme\n");
        else
            printf("video stream 0x%x: %lu pictures read, %lu caption byte pairs, %d captions\n", s.video_pid, s.pictures, s.pairs, shown);
    }
    return 0;
}
