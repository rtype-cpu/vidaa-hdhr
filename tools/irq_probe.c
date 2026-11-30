/* Can the screen's refresh be followed by watching an interrupt counter? Reads /proc/interrupts as fast as
 * it can for a short while, and for each named interrupt reports when its count went up: the period, how
 * steady it is, and what each read cost. Reads only.
 *   on the TV: ./irq_probe <milliseconds> <name> [<name> ...]     e.g. ./irq_probe 400 E_INT_IRQ_DC E_INT_IRQ_DIPW
 * Not for a release: a checking tool. */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

int main(int argc, char **argv)
{
    static char text[65536];
    double span = argc > 1 ? atof(argv[1]) : 400, began = now_ms(), t = began, cost = 0;
    unsigned long last[8] = { 0 };
    double edge[8][64], prev_read = began;
    int edges[8] = { 0 }, names = argc - 2 > 8 ? 8 : argc - 2, reads = 0, k, fd = open("/proc/interrupts", O_RDONLY);
    if (fd < 0 || names < 1)
        return 1;
    while (t - began < span) {
        int n;
        double before = now_ms();
        lseek(fd, 0, SEEK_SET);
        n = (int)read(fd, text, sizeof(text) - 1);
        t = now_ms();
        cost += t - before;
        if (n <= 0)
            break;
        text[n] = 0;
        for (k = 0; k < names; k++) {
            char *at = strstr(text, argv[2 + k]), *line;
            unsigned long count = 0;
            if (!at)
                continue;
            for (line = at; line > text && line[-1] != '\n'; line--)
                ;
            line = strchr(line, ':');
            while (line && line < at) {             /* the counts of every processor, added up */
                char *end;
                unsigned long v = strtoul(line + 1, &end, 10);
                if (end == line + 1 || (*end != ' ' && *end != '\t'))
                    break;
                count += v;
                line = end - 1;
                while (*++line == ' ')
                    ;
                line--;
            }
            if (reads && count != last[k] && edges[k] < 64)
                edge[k][edges[k]++] = (prev_read + t) / 2;      /* it happened between the last read and this one */
            last[k] = count;
        }
        prev_read = t;
        reads++;
    }
    printf("%d reads in %.0f ms, %.3f ms a read\n", reads, t - began, cost / (reads ? reads : 1));
    for (k = 0; k < names; k++) {
        double lo = 1e9, hi = 0;
        int i;
        for (i = 1; i < edges[k]; i++) {
            double g = edge[k][i] - edge[k][i - 1];
            if (g < lo) lo = g;
            if (g > hi) hi = g;
        }
        printf("%s: %d ticks", argv[2 + k], edges[k]);
        if (edges[k] > 1)
            printf(", %.2f to %.2f ms apart, average %.3f; first at %.2f, phase %.2f ms into each 20", lo, hi,
                   (edge[k][edges[k] - 1] - edge[k][0]) / (edges[k] - 1), edge[k][0], edge[k][0] - 20.0 * (long long)(edge[k][0] / 20.0));
        printf("\n");
    }
    return 0;
}
