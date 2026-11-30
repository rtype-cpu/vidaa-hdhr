/* Test program for relay/subs.c: reads a transport stream recording and prints its teletext subtitles
 * as text, with the time, row, column and colour of each run.
 *
 *   subs_test recording.ts [programme number, 0 = the first] [json]
 *
 * Any HDHomeRun channel recording will do (the teletext stream is in the ordinary channel address):
 *   curl -o channel.ts "http://<HDHomeRun>:5004/auto/v<channel>?duration=30"
 * Builds on the PC:
 *   zig cc -O2 -Wall -o subs_test tools/subs_test.c relay/subs.c
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../relay/subs.h"

static const char *colour_name[8] = { "black", "red", "green", "yellow", "blue", "magenta", "cyan", "white" };
static int as_json, shown;
static long long first_pts = -1;

static void got(void *user, const struct subs_page *page)
{
    int i;
    (void)user;
    shown++;
    if (as_json) {
        static char out[8192];
        if (subs_json(page, out, sizeof(out)) >= 0)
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
               colour_name[page->run[i].colour & 7], page->run[i].tall ? " tall" : "     ", page->run[i].text);
}

int main(int argc, char **argv)
{
    static subs_t s;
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
    subs_init(&s, argc > 2 ? (unsigned)atoi(argv[2]) : 0, got, NULL);
    while ((n = fread(buf, 1, sizeof(buf), f)) >= 188)
        subs_feed_many(&s, buf, n);
    fclose(f);
    if (!as_json) {
        if (!s.text_pid)
            printf("no teletext subtitle stream is declared for this programme\n");
        else
            printf("teletext stream 0x%x, page %u%02x: %lu lines read (%lu damaged), page seen %lu times, %d subtitles\n",
                   s.text_pid, s.magazine, s.page, s.lines, s.bad_lines, s.pages, shown);
    }
    return 0;
}
