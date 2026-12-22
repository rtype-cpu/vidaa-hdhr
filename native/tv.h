/* The TV's screen, through DirectFB, and its remote, straight from the Linux input devices. */
#include <dlfcn.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include "directfb.h"

static IDirectFB *dfb;
static IDirectFBDisplayLayer *layer;
static IDirectFBWindow *window;
static IDirectFBSurface *surface;
static int premultiplied, visible;

#define MAX_REMOTES 8
static struct { int fd, number; } remotes[MAX_REMOTES];
static int nremotes, trace_keys;
static long long t_scan;

static int bit(const unsigned char *b, int n) { return b[n / 8] >> (n % 8) & 1; }
static void remotes_open(void)
{
    int n, i;
    for (n = 0; n < 32 && nremotes < MAX_REMOTES; n++) {
        char path[32], name[96] = "";
        unsigned char keys[KEY_MAX / 8 + 1] = { 0 };
        int fd;
        for (i = 0; i < nremotes && remotes[i].number != n; i++) ;
        if (i < nremotes) continue;
        snprintf(path, sizeof(path), "/dev/input/event%d", n);
        if ((fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC)) < 0) continue;
        if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys) < 0 || !bit(keys, KEY_UP) || !bit(keys, KEY_DOWN) ||
            !(bit(keys, KEY_ENTER) || bit(keys, KEY_OK) || bit(keys, KEY_SELECT))) { close(fd); continue; }
        ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
        note("remote: %s \"%s\"", path, name);
        /* read without taking it for ourselves: the launcher watches for Home on the same device */
        remotes[nremotes].fd = fd;
        remotes[nremotes++].number = n;
    }
    t_scan = now_ms() + 3000;
}

static enum key key_of(int c)
{
    if (c >= KEY_1 && c <= KEY_9) return K_0 + 1 + (c - KEY_1);
    if (c == KEY_0) return K_0;
    if (c >= KEY_NUMERIC_0 && c <= KEY_NUMERIC_9) return K_0 + (c - KEY_NUMERIC_0);
    switch (c) {
    case KEY_UP: return K_UP;
    case KEY_DOWN: return K_DOWN;
    case KEY_LEFT: return K_LEFT;
    case KEY_RIGHT: return K_RIGHT;
    case KEY_ENTER: case KEY_KPENTER: case KEY_OK: case KEY_SELECT: return K_OK;
    case KEY_BACK: case KEY_ESC: case KEY_EXIT: case KEY_BACKSPACE: return K_BACK;
    case KEY_CHANNELUP: case KEY_PAGEUP: return K_CHUP;
    case KEY_CHANNELDOWN: case KEY_PAGEDOWN: return K_CHDOWN;
    case KEY_RED: return K_RED;
    case KEY_GREEN: return K_GREEN;
    case KEY_YELLOW: return K_YELLOW;
    case KEY_BLUE: case KEY_INFO: return K_BLUE;
    case KEY_SUBTITLE: return K_SUBS;
    case KEY_HOME: case KEY_HOMEPAGE: return K_HOME;
    }
    return K_NONE;
}

static enum key next_key(void)
{
    static int last_code, last_number;
    static long long last_at;
    int i;
    if (now_ms() >= t_scan) remotes_open();             /* a Bluetooth remote may come and go */
    for (i = 0; i < nremotes; i++) {
        struct input_event e;
        ssize_t r;
        while ((r = read(remotes[i].fd, &e, sizeof(e))) == (ssize_t)sizeof(e)) {
            enum key k;
            if (e.type != EV_KEY || !e.value) continue;
            k = key_of(e.code);
            if (trace_keys || (k == K_NONE && e.value == 1)) note("button %d%s", e.code, k == K_NONE ? " (not used)" : "");
            if (k == K_NONE || (e.value == 2 && k != K_UP && k != K_DOWN && k != K_CHUP && k != K_CHDOWN)) continue;
            if (e.value == 1) {                         /* one press reported by two devices counts once */
                int again = e.code == last_code && remotes[i].number != last_number && now_ms() - last_at < 50;
                if (again) continue;
                last_code = e.code; last_number = remotes[i].number; last_at = now_ms();
            }
            return k;
        }
        if (r < 0 && errno != EAGAIN && errno != EINTR) {
            note("remote: event%d went away", remotes[i].number);
            close(remotes[i].fd);
            remotes[i--] = remotes[--nremotes];
        }
    }
    return K_NONE;
}

static void wait_for_something(int ms)
{
    struct pollfd p[MAX_REMOTES + 1];
    char drop[64];
    int i;
    p[0].fd = wake_pipe[0]; p[0].events = POLLIN;
    for (i = 0; i < nremotes; i++) { p[i + 1].fd = remotes[i].fd; p[i + 1].events = POLLIN; }
    poll(p, nremotes + 1, ms);
    while (read(wake_pipe[0], drop, sizeof(drop)) > 0) ;
}

static int screen_open(void)
{
    void *lib = dlopen("libdirectfb-1.4.so.0", RTLD_NOW | RTLD_GLOBAL);
    DFBResult (*init)(int *, char ***), (*option)(const char *, const char *), (*create)(IDirectFB **), r;
    DFBWindowDescription d;
    trace_keys = getenv("HDHR_TRACE_KEYS") != NULL;
    premultiplied = getenv("HDHR_PREMULTIPLIED") != NULL;
    if (!lib) { fprintf(stderr, "cannot load DirectFB: %s\n", dlerror()); return -1; }
    *(void **)&init = dlsym(lib, "DirectFBInit");
    *(void **)&option = dlsym(lib, "DirectFBSetOption");
    *(void **)&create = dlsym(lib, "DirectFBCreate");
    if (!init || !option || !create || init(NULL, NULL) != DFB_OK) { fprintf(stderr, "DirectFB did not start\n"); return -1; }
    option("session", "0"); option("force-slave", NULL); option("no-init-layer", NULL); option("no-sighandler", NULL);
    if (create(&dfb) != DFB_OK || !dfb) { fprintf(stderr, "could not join the TV's graphics system\n"); return -1; }
    if (dfb->GetDisplayLayer(dfb, 1, &layer) != DFB_OK || !layer) { fprintf(stderr, "no graphics layer\n"); return -1; }
    memset(&d, 0, sizeof(d));
    d.flags = 1 /* DWDESC_CAPS */ | DWDESC_WIDTH | DWDESC_HEIGHT | DWDESC_POSX | DWDESC_POSY | DWDESC_OPTIONS | DWDESC_PIXELFORMAT;
    d.caps = DWCAPS_ALPHACHANNEL;                       /* see-through where nothing is drawn: the picture is behind */
    d.width = W; d.height = H;
    d.options = DWOP_GHOST;
    d.pixelformat = DSPF_ARGB;
    r = layer->CreateWindow(layer, &d, &window);
    if (r != DFB_OK || !window) { fprintf(stderr, "no window (0x%x)\n", (unsigned)r); return -1; }
    if (window->GetSurface(window, &surface) != DFB_OK || !surface) { fprintf(stderr, "no surface\n"); return -1; }
    r = window->SetOptions(window, DWOP_ALPHACHANNEL);
    note("screen ready (options 0x%x, %s colours)", (unsigned)r, premultiplied ? "premultiplied" : "straight");
    { struct box all = { 0, 0, W, H }; screen_show(all); }
    remotes_open();
    return 0;
}

static void screen_show(struct box a)
{
    void *mem = NULL;
    int pitch = 0, x, y;
    DFBRegion region;
    DFBResult r;
    if (a.x1 <= a.x0) return;
    r = surface->Lock(surface, DSLF_WRITE, &mem, &pitch);
    if (r != DFB_OK || !mem) { note("cannot draw (0x%x)", (unsigned)r); return; }
    for (y = a.y0; y < a.y1; y++) {
        uint32_t *to = (uint32_t *)((char *)mem + y * pitch), *from = canvas + y * W;
        if (premultiplied) { memcpy(to + a.x0, from + a.x0, (a.x1 - a.x0) * 4); continue; }
        for (x = a.x0; x < a.x1; x++) {
            uint32_t c = from[x], al = c >> 24;
            if (al == 0 || al == 255) to[x] = c;
            else {
                uint32_t rr = ((c >> 16 & 255) * 255 + al / 2) / al, g = ((c >> 8 & 255) * 255 + al / 2) / al, b = ((c & 255) * 255 + al / 2) / al;
                to[x] = al << 24 | (rr > 255 ? 255 : rr) << 16 | (g > 255 ? 255 : g) << 8 | (b > 255 ? 255 : b);
            }
        }
    }
    surface->Unlock(surface);
    region.x1 = a.x0; region.y1 = a.y0; region.x2 = a.x1 - 1; region.y2 = a.y1 - 1;
    surface->Flip(surface, &region, DSFLIP_WAITFORSYNC);
    if (!visible) {
        visible = 1;
        window->SetOpacity(window, 255);
        window->RequestFocus(window);
    }
}

static void screen_close(void)
{
    while (nremotes) close(remotes[--nremotes].fd);
    if (window) window->SetOpacity(window, 0);
    if (surface) surface->Release(surface);
    if (window) { window->Destroy(window); window->Release(window); }
    if (layer) layer->Release(layer);
    if (dfb) dfb->Release(dfb);
}
