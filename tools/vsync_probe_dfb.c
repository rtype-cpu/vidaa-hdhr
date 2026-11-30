/* Does the TV's graphics system say when the screen refreshes? Joins it as the helper does and asks it to
 * wait for the next refresh (IDirectFB::WaitForSync) a number of times, printing how long each wait was.
 * Steady waits of one refresh period mean the refresh can be followed this way. Nothing is drawn and no
 * setting is changed.
 *   bash tools/tvcc -O2 -I<DirectFB 1.4 headers> -o vsync_probe_dfb tools/vsync_probe_dfb.c -ldl
 *   on the TV: ./vsync_probe_dfb [count]
 * Not for a release: a checking tool. */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <directfb.h>

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

int main(int argc, char **argv)
{
    int count = argc > 1 ? atoi(argv[1]) : 150, i, r = 0;
    void *lib = dlopen("libdirectfb-1.4.so.0", RTLD_NOW | RTLD_GLOBAL);
    DFBResult (*init)(int *, char ***);
    DFBResult (*create)(IDirectFB **);
    IDirectFB *dfb = NULL;
    double last, lo = 1e9, hi = 0, sum = 0, first, hist[8] = { 0 };
    if (!lib) {
        printf("no graphics system library: %s\n", dlerror());
        return 1;
    }
    *(void **)&init = dlsym(lib, "DirectFBInit");
    *(void **)&create = dlsym(lib, "DirectFBCreate");
    if (!init || !create || init(NULL, NULL) != DFB_OK || create(&dfb) != DFB_OK || !dfb) {
        printf("could not join the graphics system\n");
        return 1;
    }
    first = last = now_ms();
    for (i = 0; i < count; i++) {
        double t, gap;
        r = dfb->WaitForSync(dfb);
        if (r != DFB_OK)
            break;
        t = now_ms();
        gap = t - last;
        if (i) {
            if (gap < lo) lo = gap;
            if (gap > hi) hi = gap;
            sum += gap;
            hist[gap < 1 ? 0 : gap < 8 ? 1 : gap < 12 ? 2 : gap < 15 ? 3 : gap < 18 ? 4 : gap < 22 ? 5 : gap < 30 ? 6 : 7]++;
        }
        last = t;
        if (t - first > 8000)
            break;
    }
    if (r != DFB_OK)
        printf("the wait is refused (%d) after %d\n", r, i);
    if (i > 1) {
        printf("%d waits, shortest %.2f ms, longest %.2f ms, average %.3f ms\n", i, lo, hi, sum / (i - 1));
        printf("how many waits of: under 1 ms %.0f, 1-8 %.0f, 8-12 %.0f, 12-15 %.0f, 15-18 %.0f, 18-22 %.0f, 22-30 %.0f, over 30 %.0f\n",
               hist[0], hist[1], hist[2], hist[3], hist[4], hist[5], hist[6], hist[7]);
        printf("last refresh at %.3f (monotonic ms)\n", last);
    }
    dfb->Release(dfb);
    return 0;
}
