/* The stand-in for the TV on a PC: buttons from a script on standard input, pictures of the screen in files.
 *   key <name>     press a button          wait <ms>     let time pass
 *   shot <file>    save the screen (PPM)   end           leave (as SIGTERM would) */
#include <strings.h>
static long long host_until;
static int host_open(void) { return 0; }
static uint32_t host_screen[W * H];
static int screen_open(void) { char *p = getenv("HDHR_PORT"); if (p) port = atoi(p); return host_open(); }
static void screen_show(struct box a)
{
    int y;
    if (a.x1 <= a.x0) return;
    for (y = a.y0; y < a.y1; y++) memcpy(host_screen + y * W + a.x0, canvas + y * W + a.x0, (a.x1 - a.x0) * 4);
}
static void screen_close(void) { }
static void shot(const char *path)
{
    FILE *f = fopen(path, "wb");
    int i, k;
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (i = 0; i < W * H; i++) {                       /* over a made-up picture, so see-through parts are seen */
        int x = i % W, y = i / W, bg[3] = { 60 + x * 120 / W, 110 + y * 90 / H, (x / 120 + y / 120) % 2 ? 150 : 110 };
        uint32_t c = host_screen[i];
        for (k = 0; k < 3; k++) fputc((c >> (16 - 8 * k) & 255) + bg[k] * (255 - (c >> 24)) / 255, f);
    }
    fclose(f);
}
static enum key next_key(void)
{
    static const struct { const char *n; enum key k; } NAMES[] = { { "up", K_UP }, { "down", K_DOWN }, { "left", K_LEFT }, { "right", K_RIGHT }, { "ok", K_OK },
        { "back", K_BACK }, { "chup", K_CHUP }, { "chdown", K_CHDOWN }, { "red", K_RED }, { "green", K_GREEN }, { "yellow", K_YELLOW }, { "blue", K_BLUE },
        { "subs", K_SUBS }, { "home", K_HOME } };
    char line[300], a[260];
    size_t i;
    while (now_ms() >= host_until && !dirty && fgets(line, sizeof(line), stdin)) {
        if (sscanf(line, "wait %259s", a) == 1) host_until = now_ms() + atoi(a);
        else if (sscanf(line, "shot %259s", a) == 1) shot(a);
        else if (!strncmp(line, "end", 3)) stop_asked = 1;
        else if (sscanf(line, "key %259s", a) == 1) {
            if (a[0] >= '0' && a[0] <= '9') return K_0 + (a[0] - '0');
            for (i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) if (!strcasecmp(NAMES[i].n, a)) return NAMES[i].k;
        }
    }
    return K_NONE;
}
static void wait_for_something(int ms)
{
    struct pollfd p = { wake_pipe[0], POLLIN, 0 };
    char drop[64];
    poll(&p, 1, ms < 10 ? ms : 10);
    while (read(wake_pipe[0], drop, sizeof(drop)) > 0) ;
}
