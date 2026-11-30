/* Test tool for relay/hdhrctl.c: reads and sets values on an HDHomeRun, and asks a tuner to pass more
 * packet numbers.
 *
 *   hdhrctl_test <HDHomeRun address> <name> [name ...]        read values ("help" lists the names)
 *   hdhrctl_test <HDHomeRun address> <name>=<value>           set one
 *   hdhrctl_test <HDHomeRun address> add <tuner> <key> <pid> [...]   e.g. add tuner1 731942 0x12 0x14
 *                                              (widens a playing tuner's filter and locks it with the key)
 *   hdhrctl_test <HDHomeRun address> release <tuner> <key>    takes that lock off again
 *   hdhrctl_test <HDHomeRun address> stale <how many tuners>  opens locks of ours left on idle tuners
 *
 * Builds for the TV:  bash tools/tvcc -O2 -Wall -o hdhrctl_test tools/hdhrctl_test.c relay/hdhrctl.c
 * It uses BSD sockets, so it does not build with the plain PC compiler on Windows.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../relay/hdhrctl.h"

int main(int argc, char **argv)
{
    static char out[4096];
    int i, r, worst = 0;
    if (argc < 3) {
        fprintf(stderr, "usage: %s <address> <name> ... | <name>=<value> | add <tuner> <pid> ...\n", argv[0]);
        return 2;
    }
    if (!strcmp(argv[2], "release") && argc >= 5) {
        r = hdhrctl_release(argv[1], argv[3], strtoul(argv[4], NULL, 0), 350);
        printf("%s\n", r == 0 ? "released" : r == 1 ? "refused" : "no answer");
        return r == 0 ? 0 : 1;
    }
    if (!strcmp(argv[2], "stale") && argc >= 4) {
        r = hdhrctl_release_stale(argv[1], atoi(argv[3]), 350);
        printf("%d lock%s of ours opened\n", r, r == 1 ? "" : "s");
        return r < 0;
    }
    if (!strcmp(argv[2], "add") && argc >= 6) {
        unsigned pids[32];
        int n = 0;
        for (i = 5; i < argc && n < 32; i++)
            pids[n++] = (unsigned)strtoul(argv[i], NULL, 0);
        r = hdhrctl_add_pids(argv[1], argv[3], pids, n, strtoul(argv[4], NULL, 0), out, sizeof(out), 350);
        printf("%s: %s\n", r == 0 ? "done" : r == 1 ? "refused" : "no answer", out);
        return r == 0 ? 0 : 1;
    }
    for (i = 2; i < argc; i++) {
        char *eq = strchr(argv[i], '=');
        if (eq) {
            *eq = 0;
            r = hdhrctl_set(argv[1], argv[i], eq + 1, 0, out, sizeof(out), 3000);
        } else
            r = hdhrctl_get(argv[1], argv[i], out, sizeof(out), 3000);
        printf("%s%s = %s%s\n", r == 1 ? "(error) " : r < 0 ? "(no answer) " : "", argv[i], out, "");
        if (r)
            worst = 1;
    }
    return worst;
}
