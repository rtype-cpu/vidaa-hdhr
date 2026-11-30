/* Does the TV say when its screen refreshes? Asks the frame buffer devices to wait for the next refresh
 * (the ordinary Linux request, FBIO_WAITFORVSYNC) a hundred times each and prints how long each wait
 * was. Steady waits of 20 ms (50 a second) would mean the refresh can be followed this way.
 * Reads only: nothing on the screen is changed.
 *   bash tools/tvcc -O2 -o vsync_probe tools/vsync_probe.c ; run on the TV: ./vsync_probe [count]
 * Not for a release: a checking tool. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define FBIO_WAITFORVSYNC _IOW('F', 0x20, unsigned int)

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

int main(int argc, char **argv)
{
    int count = argc > 1 ? atoi(argv[1]) : 100, d;
    for (d = 0; d < 3; d++) {
        char name[32];
        int fd, i, failed = 0;
        double last, lo = 1e9, hi = 0, sum = 0, first;
        snprintf(name, sizeof(name), "/dev/fb%d", d);
        fd = open(name, O_RDONLY);
        if (fd < 0) {
            printf("%s: cannot be opened (%s)\n", name, strerror(errno));
            continue;
        }
        first = last = now_ms();
        for (i = 0; i < count; i++) {
            unsigned int which = 0;
            double t;
            if (ioctl(fd, FBIO_WAITFORVSYNC, &which) != 0) {
                printf("%s: the wait is refused (%s)\n", name, strerror(errno));
                failed = 1;
                break;
            }
            t = now_ms();
            if (i) {
                double gap = t - last;
                if (gap < lo) lo = gap;
                if (gap > hi) hi = gap;
                sum += gap;
            }
            last = t;
            if (t - first > 6000)
                break;
        }
        if (!failed && i > 1)
            printf("%s: %d waits, shortest %.2f ms, longest %.2f ms, average %.3f ms; last refresh at %.3f (monotonic ms)\n",
                   name, i, lo, hi, sum / (i - 1), last);
        close(fd);
    }
    return 0;
}
