/* hdhr-relay: sits between an HDHomeRun and the TV's own media player.
 *
 * For the TV's player it passes on only the picture and the chosen sound track of a channel, and
 * rewrites the programme table to match, so the player is not left to choose among teletext, further
 * sound tracks and broadcaster data. Nothing is re-encoded.
 *
 *   GET /ch/<number>[?audio=<n>]   the channel, trimmed, as an endless video/mpeg stream
 *   GET /sd/<number>[?audio=<n>]   the channel deinterlaced here to 576p50 (for SD channels);
 *                                  &size=720 or 1080 also scales it up, &scaler=lanczos|bicubic|spline|bilinear,
 *                                  &width=720..1920 makes it narrower than full width (cheaper)
 *                                  &gpu=1 does the deinterlacing and scaling on the graphics chip
 *                                  &direct=1 (with gpu size) shows the pictures straight on the TV's video plane;
 *                                  the answer is then only a token stream; the helper plays the sound
 *   GET /lineup.json               the HDHomeRun's channel list, readable by a web page
 *   GET /status                    one line of text
 *   GET /tuners.json               the HDHomeRun's own account of its tuners (channel, signal, quality)
 *   GET /nownext/<number>          the programme on that channel now and the one after, from the broadcast
 *   GET /subs                      the subtitle that belongs on screen now (hardware-decoded channels)
 *   GET /discover.json             the HDHomeRun's description of itself (the page reads its guide key from it)
 *   GET /schedule/<number>         the broadcast's own schedule for a channel, the coming hours
 *   GET /tracks                    the playing channel's sound tracks: language and kind of each
 *   GET /mp/play?ch=<n>[&cat=..]   play a channel through the TV's own media player (its media app's set-up); /mp/stop, /mp/state
 *   GET /details                   what is known about the picture: the stream's video, the TV category chosen and why, the helper's latest lines
 *   GET /reception                 the playing channel's reception faults (lost or damaged packets) in the last minute
 *   GET /shape                     the playing programme's stated shape (4:3 or 16:9), size and rate
 *   GET /devices.json              every HDHomeRun found on the home network, and which is in use
 *   GET /device/<address>          use that HDHomeRun from now on (remembered)
 *   GET /chip/<pq|xc>/<NAME=VALUE>  one command for the video chip's debug node (picture experiments)
 *
 * It listens on 127.0.0.1 only, serves one viewer (a new channel request ends the previous one, which
 * frees its tuner), and exits by itself after a while with nobody connected.
 *
 * While it runs, the TV's deinterlacer has its film detection switched off, as the TV does for its own
 * broadcast input: the media player's default leaves it on, which weaves video-shot material into
 * combs. It is switched back on when the relay exits. Give "keep" as the fourth argument to leave the
 * TV's setting alone.
 *
 * Usage: hdhr-relay <HDHomeRun address, or "auto" to find it> [port, default 18555]
 *                   [idle seconds before exit, default 120] [keep]
 */
#define _GNU_SOURCE
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/stat.h>
#include "eit.h"
#include "subs.h"
#include "shape.h"
#include "hdhrctl.h"
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>

static char box[64];                               /* the HDHomeRun's address; see "finding the HDHomeRun" */
static int film_control = 1;

/* The video chip's debug nodes ("pq" for picture quality, "xc" for the scaler) take one command per
 * write. Every on/off switch that gets turned off is remembered, so it can be turned back on when the
 * relay exits and the TV is left as it was found. */
static char turned_off[24][2][40];      /* [n][0] = node, [n][1] = switch name */
static int n_off;

static int chip_write(const char *node, const char *cmd)
{
    char path[64];
    FILE *f;
    snprintf(path, sizeof(path), "/proc/utopia_mdb/%s", node);
    f = fopen(path, "w");
    if (!f)
        return -1;
    fprintf(f, "%s\n", cmd);
    fclose(f);
    return 0;
}

/* One command of the form NAME=VALUE, letters, digits and _ only; node is "pq" or "xc". */
static int chip_command(const char *node, const char *cmd)
{
    const char *eq, *p;
    char name[40], plain[64];
    int i, k = 0;
    /* "%20" in the address stands for a space: a few commands take several NAME=VALUE parts */
    for (p = cmd; *p && k < (int)sizeof(plain) - 1; p++) {
        if (p[0] == '%' && p[1] == '2' && p[2] == '0') {
            plain[k++] = ' ';
            p += 2;
        } else
            plain[k++] = *p;
    }
    if (*p)
        return -1;
    plain[k] = 0;
    cmd = plain;
    eq = strchr(cmd, '=');
    if ((strcmp(node, "pq") && strcmp(node, "xc")) || !eq || eq == cmd || !eq[1] || eq - cmd >= (int)sizeof(name))
        return -1;
    for (p = cmd; *p; p++)
        if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '=' || *p == ' '))
            return -1;
    memcpy(name, cmd, eq - cmd);
    name[eq - cmd] = 0;
    for (i = 0; i < n_off; i++)
        if (!strcmp(turned_off[i][0], node) && !strcmp(turned_off[i][1], name))
            break;
    if (!strcmp(name, "ForceZnr"))
        return chip_write(node, cmd);       /* normally off: left out of the "turn back on" list */
    if (!strcmp(eq + 1, "OFF")) {
        if (i == n_off && n_off < 24) {
            snprintf(turned_off[n_off][0], 40, "%s", node);
            snprintf(turned_off[n_off][1], 40, "%s", name);
            n_off++;
        }
    } else if (!strcmp(eq + 1, "ON") && i < n_off) {
        n_off--;
        memcpy(turned_off[i], turned_off[n_off], sizeof(turned_off[i]));
    }
    return chip_write(node, cmd);
}

static void broadcast_processing(int on);

static void restore_chip(void)
{
    char cmd[64];
    chip_write("pq", "ForceZnr=OFF");
    broadcast_processing(0);
    while (n_off > 0) {
        n_off--;
        snprintf(cmd, sizeof(cmd), "%s=ON", turned_off[n_off][1]);
        chip_write(turned_off[n_off][0], cmd);
    }
}

static void film_detection(int on)
{
    if (film_control)
        chip_command("pq", on ? "DI_FILM=ON" : "DI_FILM=OFF");
}

/* ---- the TV's own player, with a broadcast's picture processing ----
 *
 * The TV keeps a table of picture categories (its tuner's channels, files, network video, each HDMI
 * format ...) and sets its deinterlacing, scaling, noise reduction and sharpening by category. What its
 * media player shows is put in a "multimedia" category whatever the page asks for: a file, a stream,
 * HLS, the web's video element all end there. That category has film detection on, which combs
 * ordinary video. The category the TV's own tuner gets for a full-HD interlaced picture,
 * "DTV_FHD_I_DS", is the same but for film detection off and sharpening meant for broadcasts, and it
 * fits how the media player hands pictures on (enlarged already, so the SD broadcast categories do not
 * fit: tried, and no better).
 *
 * The picture debug node takes "FORCE_SRC_IDX=<number>" to make the TV use one category, and
 * "FORCE_SRC_IDX=RESET" to give the choice back. (What it prints on being used, "MMDS force frame",
 * says something else; the category the TV then loads is the one asked for.) So while an interlaced
 * channel is going to the TV's own player the broadcast category is forced, and it is given back when
 * the channel stops, on a channel change and when the relay exits.
 *
 * The number is looked up by name in the TV's own table (/vendormodel/pq/Main_Text.bin), never
 * assumed: on a TV whose table has no such name nothing is forced.
 */
/* the TV's table of category names, read once; the number of a name, or -1 */
static int category_index(const char *name)
{
    static unsigned char text[1 << 20];
    static size_t n, base;
    static unsigned count;
    static int loaded;
    size_t i, want = strlen(name);
    unsigned k;
    if (!loaded) {
        FILE *f = fopen("/vendormodel/pq/Main_Text.bin", "rb");
        loaded = 1;
        if (!f)
            return -1;
        n = fread(text, 1, sizeof(text), f);
        fclose(f);
        for (i = 0; i + 32 < n; i++)
            if (!memcmp(text + i, "INPUTSRCTYPE", 12))
                break;
        if (i + 32 >= n)
            return -1;
        base = i + 16;
        count = text[base] | (text[base + 1] << 8);
    }
    if (!count)
        return -1;
    for (k = 0; k < count && base + 2 + (k + 1) * 6 <= n; k++) {
        const unsigned char *e = text + base + 2 + k * 6;
        unsigned len = e[0] | (e[1] << 8);
        size_t off = e[2] | (e[3] << 8) | (e[4] << 16) | ((size_t)e[5] << 24);
        if (off + want < n && len >= want && !memcmp(text + off, name, want) && (len == want || text[off + want] == 0))
            return (int)k;
    }
    return -1;
}

static int broadcast_category(void)
{
    return category_index("DTV_FHD_I_DS");
}

/* on = 1: the TV's player is to treat what it shows as a broadcast; 0: the TV chooses again */
static void broadcast_processing(int on)
{
    char cmd[40];
    int idx = film_control ? broadcast_category() : -1;
    if (idx < 0)
        return;
    if (on)
        snprintf(cmd, sizeof(cmd), "FORCE_SRC_IDX=%d", idx);
    else
        snprintf(cmd, sizeof(cmd), "FORCE_SRC_IDX=RESET");
    chip_write("pq", cmd);
}

static void info_release(void);

/* ---- the TV's own media player, for the picture mode "TV's media player" ----
 *
 * The TV's media service sets a picture up one way for its media app ("LocalMedia": a full-HD picture
 * box and the media app's picture processing) and another for web pages (a 4K box), and the first looks
 * better. A page cannot ask for the first; a program of ours can, through the model add-on of the TV's
 * phoenix service. media-helper.js (run with phoenix's own Node.js program) drives that player; the relay
 * starts it when the page first asks for the mode, tells it which channel to play (a /ch/ address of the
 * relay's, so everything the relay does to a channel still applies), and ends it when the relay ends.
 *   GET /mp/play?ch=<n>[&cat=<name>][&audio=<n>]   play a channel through the TV's media player
 *   GET /mp/stop                                   stop it
 *   GET /mp/state                                  what the helper is doing (MEDIA_STATUS)
 * The page asks for the state every few seconds; when it has asked nothing for MEDIA_QUIET seconds (it
 * was closed without saying so), the player is stopped. */
#define MEDIA_STATUS "/dev/shm/hdhr-media.json"
/* where our own files are: the packaged app (native/) runs from a read-only folder and says so */
#define FROM_ENV(name, usual) (getenv(name) ? getenv(name) : (usual))
#define MEDIA_HELPER_JS FROM_ENV("HDHR_MEDIA_JS", "/APPS/hdhr/media-helper.js")
#define PHOENIX_BIN "/APPS/pkgs/tv.vidaa.app.phoenix/current/bin/phoenix"
#define MEDIA_QUIET 25
static pid_t media_pid;
static int media_in = -1, media_playing;
static double media_seen;

/* phoenix's library path, taken from the running phoenix (its add-on needs the TV's libraries) */
static void media_library_path(char *out, size_t room)
{
    DIR *d = opendir("/proc");
    struct dirent *e;
    snprintf(out, room, "LD_LIBRARY_PATH=/usr/local/lib:/lib:/basic:/basic/lib:/basic/lib/directfb:/vendor/lib:/vendor/lib/appipc:"
             "/vendor/lib/aipq:/vendor/lib/utopia:/vendor/lib/utopia/mi_ipc_client:/vendor/lib/playready:/vendor/lib/WVCENC:"
             "/vendor/lib/marlin:/opt/mmlib:/opt/hisenseUI/lib");
    while (d && (e = readdir(d))) {
        char path[64], comm[32] = "", env[16384];
        int fd, n, i;
        if (e->d_name[0] < '0' || e->d_name[0] > '9')
            continue;
        snprintf(path, sizeof(path), "/proc/%s/comm", e->d_name);
        if ((fd = open(path, O_RDONLY)) < 0)
            continue;
        n = read(fd, comm, sizeof(comm) - 1);
        close(fd);
        if (n <= 0 || strncmp(comm, "phoenix", 7))
            continue;
        snprintf(path, sizeof(path), "/proc/%s/environ", e->d_name);
        if ((fd = open(path, O_RDONLY)) < 0)
            continue;
        n = read(fd, env, sizeof(env) - 1);
        close(fd);
        for (i = 0; n > 0 && i < n; i += strlen(env + i) + 1) {
            env[n] = 0;
            if (!strncmp(env + i, "LD_LIBRARY_PATH=", 16)) {
                snprintf(out, room, "%s", env + i);
                break;
            }
        }
        break;
    }
    if (d)
        closedir(d);
}

static void media_send(const char *line)
{
    if (media_in >= 0 && write(media_in, line, strlen(line)) < 0) {
        close(media_in);
        media_in = -1;
    }
}

static int media_start(void)
{
    int p[2];
    static char ld[16400];
    if (media_pid > 0 && media_in >= 0)
        return 0;
    if (access(PHOENIX_BIN, X_OK) || access(MEDIA_HELPER_JS, R_OK) || pipe(p))
        return -1;
    media_library_path(ld, sizeof(ld));
    unlink(MEDIA_STATUS);
    media_pid = fork();
    if (media_pid == 0) {
        char *envp[] = { ld, "HOME=/tmp", "PATH=/usr/bin:/bin:/usr/local/bin", NULL };
        int o = open("/tmp/hdhr-media.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        dup2(p[0], 0);
        if (o >= 0) {
            dup2(o, 1);
            dup2(o, 2);
        }
        close(p[0]);
        close(p[1]);
        {                                   /* nothing else of the relay's: not its listening socket (a new relay
                                             * could not start while the helper lives) nor a caller's connection */
            int fd;
            for (fd = 3; fd < 1024; fd++)
                close(fd);
        }
        if (chdir("/tmp")) { /* the helper does not care where it runs */ }
        execle(PHOENIX_BIN, "phoenix", MEDIA_HELPER_JS, (char *)NULL, envp);
        _exit(127);
    }
    close(p[0]);
    if (media_pid < 0) {
        close(p[1]);
        media_pid = 0;
        return -1;
    }
    media_in = p[1];
    return 0;
}

/* the helper is told to stop and ends when its input closes; if it does not, it is ended outright */
static void media_end(void)
{
    int waited;
    if (media_pid <= 0)
        return;
    media_send("stop\n");
    if (media_in >= 0)
        close(media_in);
    media_in = -1;
    for (waited = 0; waited < 40 && waitpid(media_pid, NULL, WNOHANG) == 0; waited++)
        usleep(50000);
    if (waited == 40) {
        kill(media_pid, SIGTERM);
        usleep(800000);
        kill(media_pid, SIGKILL);
        waitpid(media_pid, NULL, 0);
    }
    media_pid = 0;
    media_playing = 0;
}

static void leave(int sig)
{
    (void)sig;
    media_send("stop\n");   /* the TV's media player, if it plays for us: stopped and removed (the helper
                             * ends with the rest just below, and stops its player on the way out too) */
    if (media_pid > 0)
        usleep(800000);
    info_release();         /* no tuner of the HDHomeRun's is left locked by us */
    restore_chip();
    kill(0, SIGTERM);       /* the viewer's process too, so its tuner is let go */
    usleep(1200000);
    signal(SIGKILL, SIG_DFL);
    kill(0, SIGKILL);       /* whatever did not stop when asked; this ends the relay as well */
    _exit(0);
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static int write_all(int fd, const void *data, size_t n)
{
    const char *p = data;
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static int say(int fd, const char *s) { return write_all(fd, s, strlen(s)); }

/* Connects to the HDHomeRun, sends a GET, skips the answer's headers. Returns the socket, with any
 * body bytes that arrived with the headers in `first` (`*nfirst` of them), or -1. `*status` is the
 * HTTP status. */
/* ---- finding the HDHomeRun ----
 *
 * Given "auto" in place of an address (or nothing), the relay finds the HDHomeRun itself. Every HDHomeRun
 * answers a small request sent to everyone on the home network (UDP port 65001): type 2 "discover",
 * asking for device type 1 (a tuner) with any device number, closed by a CRC-32; the answer is type 3
 * and comes from the device's own address, which is all that is needed here. Nothing leaves the home
 * network. The address that worked last is kept in a small file and tried first, so starting up is
 * not slowed by a search; if it stops answering (the router gave the HDHomeRun a new address), the
 * search is made again. With more than one HDHomeRun the remembered one is preferred, else the first
 * to answer.
 */
#define BOX_FILE FROM_ENV("HDHR_BOX_FILE", "/APPS/hdhr/hdhomerun.addr")
static int box_auto;
static double box_checked;

static unsigned crc32_le(const unsigned char *p, int n)
{
    unsigned c = 0xFFFFFFFFu;
    int k;
    while (n--) {
        c ^= *p++;
        for (k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

/* does anything answer on the address's web port within `ms`? */
static int box_alive(const char *ip, int ms)
{
    struct sockaddr_in a;
    struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
    fd_set w;
    int s, err = 0, ok = 0;
    socklen_t len = sizeof(err);
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(80);
    if (inet_pton(AF_INET, ip, &a.sin_addr) != 1)
        return 0;
    s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0)
        return 0;
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) == 0)
        ok = 1;
    else if (errno == EINPROGRESS) {
        FD_ZERO(&w);
        FD_SET(s, &w);
        if (select(s + 1, NULL, &w, NULL, &tv) > 0 && getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0)
            ok = 1;
    }
    close(s);
    return ok;
}

/* asks the home network for HDHomeRuns; the chosen one's address goes to `out`. Returns how many answered. */
static char found_ips[8][64];                      /* with collect_all set: every HDHomeRun that answered */
static int found_n, collect_all;

static int box_discover(char *out, size_t room, const char *prefer)
{
    unsigned char req[20] = { 0x00, 0x02, 0x00, 0x0c, 0x01, 0x04, 0x00, 0x00, 0x00, 0x01, 0x02, 0x04, 0xff, 0xff, 0xff, 0xff };
    struct sockaddr_in to, me;
    struct ifaddrs *list = NULL, *i;
    unsigned crc = crc32_le(req, 16);
    int s, one = 1, found = 0, sends = 0, swept = 0;
    double began = now(), first_at = 0;
    req[16] = crc & 255; req[17] = (crc >> 8) & 255; req[18] = (crc >> 16) & 255; req[19] = (crc >> 24) & 255;
    s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0)
        return 0;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    memset(&me, 0, sizeof(me));
    me.sin_family = AF_INET;
    bind(s, (struct sockaddr *)&me, sizeof(me));
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(65001);
    getifaddrs(&list);
    while (now() - began < 3.5 && (!first_at || now() - first_at < (collect_all ? 1.2 : 0.15))) {
        /* The request is sent again every 300 ms. A single one can go unanswered: the HDHomeRun has to
         * look up the TV's hardware address before it can answer, and drops the answer it could not
         * send yet. By the second request it knows where to send it. */
        if (sends < 6 && now() - began >= sends * 0.3) {
            sends++;
            to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
            sendto(s, req, sizeof(req), 0, (struct sockaddr *)&to, sizeof(to));
            for (i = list; i; i = i->ifa_next)      /* and to each network the TV is on, by its own broadcast address */
                if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && (i->ifa_flags & IFF_BROADCAST) && (i->ifa_flags & IFF_UP) && i->ifa_broadaddr) {
                    to.sin_addr = ((struct sockaddr_in *)i->ifa_broadaddr)->sin_addr;
                    sendto(s, req, sizeof(req), 0, (struct sockaddr *)&to, sizeof(to));
                }
        }
        /* Still nothing after 0.7 s: ask every address on the TV's own network one by one. From a TV on
         * Wi-Fi, requests sent to everyone can go unanswered even when repeated, while one sent straight
         * to the HDHomeRun is answered at once. To answer, the HDHomeRun must first ask the network for
         * the TV's hardware address, and a TV on Wi-Fi can miss that question; a request sent straight to
         * the HDHomeRun carries the TV's hardware address with it. Only for home-sized networks (up to
         * 1022 addresses); the requests are 20 bytes each, 2 ms apart. */
        if (!swept && !found && now() - began > 0.7) {
            swept = 1;
            for (i = list; i; i = i->ifa_next)
                if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && (i->ifa_flags & IFF_BROADCAST) && (i->ifa_flags & IFF_UP) && i->ifa_netmask) {
                    unsigned own = ntohl(((struct sockaddr_in *)i->ifa_addr)->sin_addr.s_addr);
                    unsigned mask = ntohl(((struct sockaddr_in *)i->ifa_netmask)->sin_addr.s_addr), h;
                    if (~mask > 1023 || ~mask < 3)
                        continue;
                    for (h = 1; h < ~mask; h++) {
                        unsigned ip = (own & mask) | h;
                        if (ip == own)
                            continue;
                        to.sin_addr.s_addr = htonl(ip);
                        sendto(s, req, sizeof(req), 0, (struct sockaddr *)&to, sizeof(to));
                        usleep(2000);
                    }
                }
        }
        unsigned char buf[1500];
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        struct timeval tv = { 0, 50000 };
        char ip[64];
        fd_set r;
        int n, len;
        FD_ZERO(&r);
        FD_SET(s, &r);
        if (select(s + 1, &r, NULL, NULL, &tv) <= 0)
            continue;
        n = recvfrom(s, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fl);
        if (n < 8 || buf[0] != 0x00 || buf[1] != 0x03)
            continue;
        len = (buf[2] << 8) | buf[3];
        if (len + 8 > n)
            continue;
        crc = crc32_le(buf, len + 4);
        if (buf[len + 4] != (crc & 255) || buf[len + 5] != ((crc >> 8) & 255) || buf[len + 6] != ((crc >> 16) & 255) || buf[len + 7] != ((crc >> 24) & 255))
            continue;
        if (!inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip)))
            continue;
        if (collect_all) {                          /* each device once, however many times it answers */
            int k, seen = 0;
            for (k = 0; k < found_n; k++)
                if (!strcmp(found_ips[k], ip))
                    seen = 1;
            if (!seen && found_n < 8)
                snprintf(found_ips[found_n++], sizeof(found_ips[0]), "%s", ip);
        }
        if (!found || (prefer && !strcmp(ip, prefer)))
            snprintf(out, room, "%s", ip);
        if (!found)
            first_at = now();
        found++;
        if (prefer && !strcmp(ip, prefer))
            break;
    }
    if (list)
        freeifaddrs(list);
    close(s);
    return found;
}

/* makes sure `box` is an HDHomeRun that answers; searches when it is not. Cheap when all is well. */
static void find_box(int force)
{
    char got[64] = "", was[64];
    FILE *f;
    if (!box_auto)
        return;
    if (!force && box[0] && now() - box_checked < 30.0)
        return;
    box_checked = now();
    if (box[0] && box_alive(box, 400))
        return;
    snprintf(was, sizeof(was), "%s", box);
    if (box_discover(got, sizeof(got), box[0] ? box : NULL) > 0 && got[0]) {
        snprintf(box, sizeof(box), "%s", got);
        if (strcmp(was, box) && (f = fopen(BOX_FILE, "w"))) {
            fprintf(f, "%s\n", box);
            fclose(f);
        }
    } else
        box_checked = now() - 25.0;                 /* none found: look again in a few seconds, not thirty */
}

static char box_resource[16];                       /* which tuner served the last request ("tuner1"), from its answer */
static char box_reason[96];                         /* why the HDHomeRun refused the last request, in its words */

static const char *box_quick;                       /* a channel number: give up on it early if its tuner sends nothing */
static int box_get(int port, const char *path, unsigned char *first, int cap, int *nfirst, int *status);

/* What the tuner playing a channel is doing, from the HDHomeRun's status page: 1 if it is sending data,
 * 0 if it is sending none (*locked says whether it at least receives the frequency), -1 if not known. */
static int tuner_sending(const char *number, int *locked)
{
    static char page[4096];
    const char *keep = box_quick, *at;
    char want[40], reason[sizeof(box_reason)];
    int have = 0, status = 0, n, r, s;
    *locked = 0;
    box_quick = NULL;
    memcpy(reason, box_reason, sizeof(reason));
    s = box_get(80, "/status.json", (unsigned char *)page, sizeof(page) - 1, &have, &status);
    memcpy(box_reason, reason, sizeof(reason));
    box_quick = keep;
    if (s < 0)
        return -1;
    n = have;
    while (n < (int)sizeof(page) - 1 && (r = read(s, page + n, sizeof(page) - 1 - n)) > 0)
        n += r;
    close(s);
    page[n] = 0;
    snprintf(want, sizeof(want), "\"VctNumber\":\"%s\"", number);
    at = strstr(page, want);
    if (status != 200 || !at)
        return -1;                                  /* no tuner has been given the channel (yet) */
    {
        const char *end = strchr(at, '}'), *rate = strstr(at, "\"NetworkRate\":"), *sym = strstr(at, "\"SymbolQualityPercent\":");
        if (!end || !rate || rate > end)
            return -1;
        *locked = sym && sym < end && atoi(sym + 23) >= 50;
        return atoi(rate + 14) > 0;
    }
}

static int box_get(int port, const char *path, unsigned char *first, int cap, int *nfirst, int *status)
{
    struct sockaddr_in a;
    struct timeval tv = { 8, 0 };
    char req[256], head[4096];
    int s, n = 0, r;
    char *end = NULL;
    *nfirst = 0;
    *status = 0;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    if (inet_pton(AF_INET, box, &a.sin_addr) != 1)
        return -1;
    s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0)
        return -1;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) < 0) {
        close(s);
        return -1;
    }
    snprintf(req, sizeof(req), "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: hdhr-relay\r\nConnection: close\r\n\r\n", path, box);
    if (say(s, req) < 0) {
        close(s);
        return -1;
    }
    {
        /* A channel that sends nothing keeps the HDHomeRun silent for eight seconds or more before it
         * gives up. Its status page knows much sooner: a working channel is sending within half a second.
         * So for a channel request, after two seconds of silence the tuner is looked at, and again a
         * little later; twice "sending nothing" ends the wait, with the reason. */
        double began = now();
        int idle_looks = 0;
        const char *quick = box_quick;
        while (n < (int)sizeof(head) - 1) {
            if (quick) {
                fd_set f;
                struct timeval step = { 0, 400000 };
                FD_ZERO(&f);
                FD_SET(s, &f);
                if (select(s + 1, &f, NULL, NULL, &step) <= 0) {
                    if (now() - began > 8.0)
                        break;
                    if (now() - began > 2.0 + idle_looks * 0.8) {
                        int locked = 0, sending = tuner_sending(quick, &locked);
                        if (sending == 0 && ++idle_looks >= 2) {
                            close(s);
                            snprintf(box_reason, sizeof(box_reason), "%s", locked ? "nothing is being broadcast on this channel" : "no signal on this channel");
                            *status = 503;
                            return -2;              /* refused, with a reason: not a failure to reach the HDHomeRun */
                        }
                        if (sending != 0)
                            idle_looks = 0;
                    }
                    continue;
                }
            }
            r = read(s, head + n, sizeof(head) - 1 - n);
            if (r <= 0)
                break;
            n += r;
            head[n] = 0;
            if ((end = strstr(head, "\r\n\r\n")))
                break;
        }
    }
    if (!end) {
        close(s);
        return -1;
    }
    if (!strncmp(head, "HTTP/", 5) && strchr(head, ' '))
        *status = atoi(strchr(head, ' ') + 1);
    {
        /* when it refuses, the HDHomeRun says why in a header of its own ("805 All Tuners In Use"...) */
        const char *why = strcasestr(head, "\r\nX-HDHomeRun-Error:");
        const char *res = strcasestr(head, "\r\nX-HDHomeRun-Resource:");
        box_resource[0] = 0;
        if (res && res < end) {
            size_t k = 0;
            for (res += 23; *res == ' '; res++)
                ;
            while (k < sizeof(box_resource) - 1 && res[k] && res[k] != '\r' && res[k] != '\n')
                k++;
            memcpy(box_resource, res, k);
            box_resource[k] = 0;
        }
        box_reason[0] = 0;
        if (why && why < end) {
            size_t n = 0;
            for (why += 20; *why == ' '; why++)
                ;
            while (n < sizeof(box_reason) - 1 && why[n] && why[n] != '\r' && why[n] != '\n')
                n++;
            memcpy(box_reason, why, n);
            box_reason[n] = 0;
        }
    }
    end += 4;
    *nfirst = n - (int)(end - head);
    if (*nfirst > cap)
        *nfirst = cap;
    memcpy(first, end, *nfirst);
    return s;
}

/* ---- the trimming ---- */

static unsigned crc32_mpeg(const unsigned char *d, int n)
{
    unsigned crc = 0xFFFFFFFFu;
    int i, b;
    for (i = 0; i < n; i++) {
        crc ^= (unsigned)d[i] << 24;
        for (b = 0; b < 8; b++)
            crc = (crc & 0x80000000u) ? (crc << 1) ^ 0x04C11DB7u : crc << 1;
    }
    return crc;
}

struct trim {
    int pmt_pid, video_pid, want_audio, ready, started;
    unsigned char keep[8192];
    unsigned char pat[188], section[188];
    int have_pat, section_len;
    double pmt_at;
    /* the channel's sound tracks, in the order the stream lists them (the order "audio=N" counts in) */
    int audio_count;
    int audio_pid[8];
    char audio_lang[8][4];                          /* three-letter language code, or empty */
    unsigned char audio_kind[8];                    /* 0 ordinary, 2 for the hearing impaired, 3 audio description */
};

/* offset of the payload in a packet, or -1 */
static int payload_at(const unsigned char *p)
{
    int afc = (p[3] >> 4) & 3, off = 4;
    if (afc & 2)
        off += 1 + p[4];
    return (afc & 1) && off < 188 ? off : -1;
}

static int is_video(int t) { return t == 0x01 || t == 0x02 || t == 0x1B || t == 0x24; }

/* Reads the programme table once: decides what to keep and builds the replacement table. */
static void read_pmt(struct trim *t, const unsigned char *sec, int len)
{
    unsigned char body[188];
    int pil, i, n, audio_seen = 0, got_audio = 0;
    unsigned c;
    if (len < 16 || len > 180)
        return;
    pil = ((sec[10] & 0x0F) << 8) | sec[11];
    if (12 + pil > len - 4)
        return;
    memset(t->keep, 0, sizeof(t->keep));
    t->keep[((sec[8] & 0x1F) << 8) | sec[9]] = 1;      /* the clock reference */
    memcpy(body, sec, 12 + pil);
    n = 12 + pil;
    for (i = 12 + pil; i + 5 <= len - 4;) {
        int st = sec[i], pid = ((sec[i + 1] & 0x1F) << 8) | sec[i + 2], el = ((sec[i + 3] & 0x0F) << 8) | sec[i + 4];
        int j, ac3 = 0, audio, take;
        if (i + 5 + el > len - 4)
            break;
        for (j = i + 5; j + 1 < i + 5 + el; j += 2 + sec[j + 1])
            if (sec[j] == 0x6A || sec[j] == 0x7A)
                ac3 = 1;
        audio = st == 0x03 || st == 0x04 || st == 0x0F || st == 0x11 || (st == 0x06 && ac3);
        take = (is_video(st) && t->video_pid < 0) || (audio && !got_audio && audio_seen == t->want_audio);
        if (is_video(st) && t->video_pid < 0)
            t->video_pid = pid;
        if (audio) {
            if (audio_seen < 8) {
                t->audio_pid[audio_seen] = pid;
                t->audio_lang[audio_seen][0] = 0;
                t->audio_kind[audio_seen] = 0;
                for (j = i + 5; j + 1 < i + 5 + el; j += 2 + sec[j + 1])
                    if (sec[j] == 0x0A && sec[j + 1] >= 4 && j + 5 < i + 5 + el) {   /* language and kind of track */
                        memcpy(t->audio_lang[audio_seen], sec + j + 2, 3);
                        t->audio_lang[audio_seen][3] = 0;
                        t->audio_kind[audio_seen] = sec[j + 5];
                    }
            }
            audio_seen++;
            if (take)
                got_audio = 1;
        }
        if (take && n + 5 + el <= 170) {
            memcpy(body + n, sec + i, 5 + el);
            n += 5 + el;
            t->keep[pid] = 1;
        }
        i += 5 + el;
    }
    body[1] = (body[1] & 0xF0) | (((n - 3 + 4) >> 8) & 0x0F);
    body[2] = (n - 3 + 4) & 0xFF;
    c = crc32_mpeg(body, n);
    body[n++] = c >> 24; body[n++] = (c >> 16) & 255; body[n++] = (c >> 8) & 255; body[n++] = c & 255;
    memcpy(t->section, body, n);
    t->section_len = n;
    t->audio_count = audio_seen > 8 ? 8 : audio_seen;
    t->ready = 1;
    t->pmt_at = now();
}

/* One packet in; returns how many bytes (0, 188 or 376) were put in `out`. */
static int trim_packet(struct trim *t, const unsigned char *p, unsigned char *out)
{
    int pid = ((p[1] & 0x1F) << 8) | p[2], off, n = 0;
    if (pid == 0) {
        off = payload_at(p);
        if (t->pmt_pid < 0 && off >= 0 && (p[1] & 0x40) && off + 1 + p[off] + 12 <= 188) {
            const unsigned char *s = p + off + 1 + p[off];
            int len = ((s[1] & 0x0F) << 8) | s[2], i;
            for (i = 8; i + 4 <= 3 + len - 4 && s + i + 4 <= p + 188; i += 4)
                if ((s[i] << 8) | s[i + 1]) {
                    t->pmt_pid = ((s[i + 2] & 0x1F) << 8) | s[i + 3];
                    break;
                }
        }
        memcpy(t->pat, p, 188);
        t->have_pat = 1;
        if (!t->started)
            return 0;
        memcpy(out, p, 188);
        return 188;
    }
    if (pid == t->pmt_pid) {
        off = payload_at(p);
        if (off < 0 || !(p[1] & 0x40))
            return 0;
        if (!t->ready && off + 1 + p[off] + 3 <= 188) {
            const unsigned char *s = p + off + 1 + p[off];
            int len = 3 + (((s[1] & 0x0F) << 8) | s[2]);
            if (s + len <= p + 188)
                read_pmt(t, s, len);
        }
        if (!t->ready || !t->started)
            return 0;
        memcpy(out, p, 4);
        out[3] = (out[3] & 0x0F) | 0x10;
        out[4] = 0;
        memcpy(out + 5, t->section, t->section_len);
        memset(out + 5 + t->section_len, 0xFF, 188 - 5 - t->section_len);
        return 188;
    }
    if (!t->ready || !t->keep[pid])
        return 0;
    if (!t->started) {
        /* begin at a picture the decoder can start from, or after 1.5 s whatever comes */
        int key = pid == t->video_pid && (p[1] & 0x40) && (p[3] & 0x20) && p[4] > 0 && (p[5] & 0x40);
        if (t->video_pid < 0) {                     /* a radio channel: no picture to wait for; begin at a sound packet's start */
            if (!(p[1] & 0x40))
                return 0;
        } else if (!key && !(pid == t->video_pid && (p[1] & 0x40) && now() - t->pmt_at > 1.5))
            return 0;
        if (!t->have_pat)
            return 0;
        t->started = 1;
        memcpy(out, t->pat, 188);
        out[188] = 0x47; out[189] = 0x40 | ((t->pmt_pid >> 8) & 0x1F); out[190] = t->pmt_pid & 0xFF; out[191] = 0x10;
        out[192] = 0;
        memcpy(out + 193, t->section, t->section_len);
        memset(out + 193 + t->section_len, 0xFF, 188 - 5 - t->section_len);
        n = 376;
    }
    memcpy(out + n, p, 188);
    return n + 188;
}

/* ---- serving ---- */

/* ---- which category, and what was decided ----
 *
 * Two ways, chosen by the page ("cat=match" on the channel's address for the second):
 *   - an interlaced channel is given the broadcast full-HD category, whatever its size and codec;
 *     a progressive one is left to the TV;
 *   - matched: the category the TV's own tuner would use for this kind of picture, named from what
 *     the video itself says (codec, lines, interlaced or not, frame rate): DTV_576i_MPEG2,
 *     DTV_1080i_50hz_H264, DTV_720p_50hz_H264 ... Where the TV has no such category, or the video is
 *     of a kind the table has no broadcast category for (HEVC, for one), the first way is used.
 *   - by hand ("cat=<name>", or "cat=none" for the TV's own choice): the page's Green button steps
 *     through categories for comparing them; a name the TV does not have falls back to the first way.
 * The TV reads the category only when the picture is set up, at the start of a channel: forcing one
 * while a channel plays changes nothing until it starts again, so the page restarts the channel.
 * What was decided is written down for the page's details panel (CATEGORY_FILE, "/details").
 */
#define CATEGORY_FILE "/dev/shm/hdhr-category.json"
static int match_categories;
/* a category chosen by hand on the page (the Green button in the matched mode): its name, or "none" for
 * the TV's own choice; empty when not chosen by hand */
static char hand_category[48];

static void matched_name(const struct shape_info *v, char *out, size_t room)
{
    const char *codec = v->codec == 2 ? "MPEG2" : v->codec == 264 ? "H264" : NULL;
    double fps = v->rate_den ? (double)v->rate_num / v->rate_den : 0;
    int il = v->interlaced == 1;
    /* the rate as the table names it: fields a second for interlaced pictures, frames for whole ones */
    const char *hz = il ? (fps > 0 && fps > 27.5 ? "60hz" : "50hz")
                        : fps <= 0 ? "50hz" : fps < 24.5 ? "24hz" : fps < 27.5 ? "50hz" : fps < 40 ? "60hz" : fps < 55 ? "50hz" : "60hz";
    out[0] = 0;
    if (!codec || v->height <= 0)
        return;
    if (v->height <= 480)
        snprintf(out, room, "DTV_480%s_%s%s", il ? "i" : "p", il && v->width == 352 ? "352x480_" : "", codec);
    else if (v->height <= 576)
        snprintf(out, room, "DTV_576%s_%s", il ? "i" : "p", codec);
    else if (v->height <= 720)
        snprintf(out, room, "DTV_720p_%s_%s", hz, codec);
    else if (v->height <= 1088)
        snprintf(out, room, "DTV_1080%s_%s_%s", il ? "i" : "p", hz, codec);
    else
        snprintf(out, room, fps >= 48 ? "DTV_4K2K_60Hz_%s" : "DTV_4K2K_%s", codec);
}

/* the passed-on channel's video has said what it is: once, the TV's player is told how to process it */
static void channel_kind(void *user, const struct shape_info *info)
{
    int *done = user, idx = -1;
    char wanted[48] = "", why[160] = "", stream[96];
    FILE *f;
    if (*done || info->interlaced == -1 || info->width <= 0)
        return;
    *done = 1;
    snprintf(stream, sizeof(stream), "%s %dx%d %s, %.2f a second", info->codec == 2 ? "MPEG-2" : info->codec == 264 ? "H.264" : "other",
             info->width, info->height, info->interlaced == 1 ? "interlaced" : "progressive",
             info->rate_den ? (double)info->rate_num / info->rate_den : 0.0);
    if (hand_category[0]) {
        int none = !strcmp(hand_category, "none");
        snprintf(wanted, sizeof(wanted), "%s", none ? "" : hand_category);
        idx = none ? -1 : category_index(hand_category);
        snprintf(why, sizeof(why), none ? "chosen by hand: the TV chooses" : idx >= 0 ? "chosen by hand" : "chosen by hand, but this TV has no such category");
        if (none)
            info = NULL;                                          /* nothing more is decided */
    } else if (match_categories) {
        matched_name(info, wanted, sizeof(wanted));
        idx = wanted[0] ? category_index(wanted) : -1;
        snprintf(why, sizeof(why), idx >= 0 ? "matched to the stream" : wanted[0] ? "this TV has no such category" : "no broadcast category for this kind of video");
    }
    if (idx < 0 && info && info->interlaced == 1) {
        idx = broadcast_category();
        snprintf(why + strlen(why), sizeof(why) - strlen(why), "%sinterlaced: the broadcast full-HD category", why[0] ? "; " : "");
    }
    if (idx < 0 && !why[0] && info)
        snprintf(why, sizeof(why), info->interlaced == 1 ? "this TV has no broadcast category: the TV chooses" : "progressive: the TV chooses");
    if (idx >= 0 && film_control) {
        char cmd[40];
        snprintf(cmd, sizeof(cmd), "FORCE_SRC_IDX=%d", idx);
        chip_write("pq", cmd);
        *done = 2;
    }
    if ((f = fopen(CATEGORY_FILE ".tmp", "w"))) {
        fprintf(f, "{\"way\":\"%s\",\"stream\":\"%s\",\"wanted\":\"%s\",\"index\":%d,\"forced\":%s,\"why\":\"%s\"}\n",
                hand_category[0] ? "chosen by hand" : match_categories ? "matched to each channel" : "broadcast full-HD for interlaced", stream, wanted, idx,
                *done == 2 ? "true" : "false", why);
        fclose(f);
        rename(CATEGORY_FILE ".tmp", CATEGORY_FILE);
    }
}

/* For the TV's media player (picture mode "TV's media player"): that player is made for files and starts
 * with almost nothing in hand; on a live channel it then runs dry again and again for about ten seconds
 * (its sound pausing and resuming), a stutter until it has built up some slack. So for it the first
 * moments of a channel are held back and handed over at once: it starts with this much in hand (2.5 s:
 * measured on HD, 1.5 s still stuttered now and then, 2.5 s and 3 s never did). Set from
 * the channel's address ("pre=<milliseconds>"), 0 for every other caller. */
static int preroll_ms;

static void serve_channel(int c, const char *number, int want_audio, int head_only)
{
    static unsigned char in[188 * 348], out[188 * 348 * 2 + 376];
    static shape_t kind;                            /* only to learn whether the video is interlaced */
    int kind_done = 0;
    struct trim t;
    char path[64];
    int s, have = 0, status = 0, r, i, one = 1;
    snprintf(path, sizeof(path), "/auto/v%s", number);
    if (head_only) {
        say(c, "HTTP/1.1 200 OK\r\nAccess-Control-Allow-Origin: *\r\nContent-Type: video/mpeg\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n");
        return;
    }
    box_quick = number;                             /* a channel sending nothing is given up on in about three seconds */
    s = box_get(5004, path, in, sizeof(in), &have, &status);
    box_quick = NULL;
    if (s < 0 || status != 200) {
        char msg[160];
        snprintf(msg, sizeof(msg), "HTTP/1.1 %d No channel\r\nContent-Type: text/plain\r\nConnection: close\r\n\r\nHDHomeRun answered %d\n",
                 status == 503 ? 503 : 502, status);
        say(c, msg);
        if (s >= 0)
            close(s);
        return;
    }
    setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    if (say(c, "HTTP/1.1 200 OK\r\nAccess-Control-Allow-Origin: *\r\nContent-Type: video/mpeg\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n") < 0) {
        close(s);
        return;
    }
    memset(&t, 0, sizeof(t));
    t.pmt_pid = t.video_pid = -1;
    t.want_audio = want_audio;
    shape_init(&kind, 0, channel_kind, &kind_done);
    unsigned char *held = NULL;
    size_t held_n = 0, held_room = 0;
    double hold_until = 0;
    if (preroll_ms > 0) {
        held_room = 8u << 20;                       /* room for a few seconds of an HD channel */
        held = malloc(held_room);
        hold_until = now() + preroll_ms / 1000.0;
    }
    for (;;) {
        int used = 0, n = 0;
        /* find packet starts: 0x47 here and one packet on */
        while (have - used >= 188) {
            if (in[used] != 0x47) {
                used++;
                continue;
            }
            if (!kind_done)
                shape_feed(&kind, in + used);   /* before the packet goes on: the TV's player sets itself up when it arrives */
            n += trim_packet(&t, in + used, out + n);
            used += 188;
        }
        if (held) {                                  /* still holding the first moments back */
            if (n && held_n + n <= held_room) {
                memcpy(held + held_n, out, n);
                held_n += n;
                n = 0;
            }
            if (now() >= hold_until || n) {          /* time is up (or no room left): all of it, at once */
                int bad = held_n && write_all(c, held, held_n) < 0;
                free(held);
                held = NULL;
                if (bad)
                    break;
            }
        }
        if (n && write_all(c, out, n) < 0)
            break;
        memmove(in, in + used, have - used);
        have -= used;
        r = read(s, in + have, sizeof(in) - have);
        if (r <= 0)
            break;
        have += r;
    }
    (void)i;
    free(held);
    close(s);
    if (kind_done)
        broadcast_processing(0);
}

/* An SD channel, deinterlaced here instead of by the TV.
 *
 * The TV's own deinterlacing of 576i through its media player leaves a fuzz around faces. Handing it
 * 576p50 avoids that: FFmpeg decodes the channel, deinterlaces it to 50 pictures a second and re-encodes
 * it as intra-only MPEG-2 at a high bit rate (cheap to encode, and the stream never leaves the TV). The
 * sound track is passed through untouched. About 1.7 of the TV's 4 cores at live pace.
 *
 * This process becomes the converter, writing straight to the viewer's connection, so ending it (a
 * channel change, the relay exiting) ends the conversion and lets go of the tuner. */
/* The graphics helper needs the TV's library folders to find the graphics library. Programs started by
 * the launcher may not have them, so they are taken from any running TV program that does. */
static void borrow_library_path(void)
{
    static char value[4096];
    char path[64], *env = NULL;
    int pid;
    if (getenv("LD_LIBRARY_PATH") && strstr(getenv("LD_LIBRARY_PATH"), "/vendor/lib"))
        return;
    for (pid = 1; pid < 32768; pid++) {
        size_t n, i;
        FILE *f;
        snprintf(path, sizeof(path), "/proc/%d/environ", pid);
        f = fopen(path, "r");
        if (!f)
            continue;
        if (!env)
            env = malloc(65536);
        n = env ? fread(env, 1, 65535, f) : 0;
        fclose(f);
        for (i = 0; i < n;) {
            size_t len = strnlen(env + i, n - i);
            if (len > 16 && !strncmp(env + i, "LD_LIBRARY_PATH=", 16) && len - 16 < sizeof(value) && memmem(env + i, len, "/vendor/lib", 11)) {
                memcpy(value, env + i + 16, len - 16);
                value[len - 16] = 0;
                setenv("LD_LIBRARY_PATH", value, 1);
                free(env);
                return;
            }
            i += len + 1;
        }
    }
    free(env);
}

#define TEST_CLIP "/tmp/hdhr-test-clip"             /* see serve_converted: a recording played once in place of a channel (test builds) */
static int clip_playing;
static char clip_codec[8];
static int enhance_wanted;                          /* enh=1 on the request: direct display with picture enhancement */
static const char *enhance_path;                    /* the request, for the enhancement's strengths */
static int hw_wanted;                               /* hw=1 on the request: the TV's hardware decoder (HD H.264) */

/* a number from the request (key=1.5) handed to the helper as an environment value, or taken away */
static void pass_number(const char *key, const char *env)
{
    char find[24], value[12];
    const char *p;
    size_t n = 0;
    snprintf(find, sizeof(find), "&%s=", key);
    p = enhance_path ? strstr(enhance_path, find) : NULL;
    if (p)
        for (p += strlen(find); n < sizeof(value) - 1 && ((*p >= '0' && *p <= '9') || *p == '.'); p++)
            value[n++] = *p;
    value[n] = 0;
    if (n)
        setenv(env, value, 1);
    else
        unsetenv(env);
}

static void pump_stream(int from, int to, const unsigned char *first, int nfirst, const char *number, int audio);   /* further down: "subtitles" */

static void serve_converted(int c, const char *number, int audio, int height, int width, const char *scaler, int gpu)
{
    const char *tool = getenv("HDHR_FFMPEG") ? getenv("HDHR_FFMPEG") : "/APPS/hdhr/ffmpeg";
    char rate[16] = "25M", peak[16] = "30M", buf[16] = "6M";
    char url[96], amap[16], vf[200];
    const char *argv[56];
    static unsigned char src_first[4096];
    int src_sock = -1, src_have = 0;
    int nul, n = 0;
    double t_request = now(), t_data = 0;           /* for timing a channel start: see the log */
    snprintf(url, sizeof(url), "http://%s:5004/auto/v%s", box, number);
    snprintf(amap, sizeof(amap), "0:a:%d", audio < 0 || audio > 7 ? 0 : audio);
    /* Optionally the picture is also scaled up here (720 or 1080 lines), keeping its shape, so that the
     * TV's own scaler has less to do: it scales 1080-line pictures far better than smaller ones. */
    /* 1440 and 2160 lines only for direct display: the hardware encoder stops at 1920x1088 */
    if (height == 720 || height == 1080 || (gpu == 2 && (height == 1440 || height == 2160))) {
        /* Broadcast SD is either wide or 4:3; its stated shape is a little off true 16:9 (it would give
         * 1962 x 1080), so the width is one of the two standard ones. The picture may also be made
         * narrower than full width (width=): the stream says what shape each pixel is, and the TV
         * stretches it. That costs less here, at some loss of sharpness on screen. */
        int full = height * 16 / 9, mbit;
        if (width < 720 || width > full)
            width = full;
        width &= ~7;
        if (gpu) {
            /* deinterlacing and scaling on the graphics chip (src/vf_tvgpu.c and src/tvgpu_helper.c): the
             * processor cannot keep up with full-width 1080p50 by itself. Always full width: the hardware
             * encoder's stream cannot say that its pixels are not square. */
            width = full;
            snprintf(vf, sizeof(vf), "tvgpu=w=%d:h=%d%s%s%s", width, height, gpu == 2 ? ":display=1" : "",
                     getenv("HDHR_HELPER") ? ":helper=" : "", FROM_ENV("HDHR_HELPER", ""));
        }
        else
            snprintf(vf, sizeof(vf), "bwdif=1,scale=w='if(gt(dar,1.5),%d,%d)':h=%d:flags=%s,setsar=%d/%d",
                     width, (width * 3 / 4) & ~1, height, scaler, height * 16, width * 9);
        mbit = (height == 720 ? 35 : 60) * width / full;
        if (mbit < 25)
            mbit = 25;
        snprintf(rate, sizeof(rate), "%dM", mbit);
        snprintf(peak, sizeof(peak), "%dM", mbit * 7 / 6);
        snprintf(buf, sizeof(buf), "%dM", mbit / 5 + 2);
    } else {
        gpu = 0;
        snprintf(vf, sizeof(vf), "bwdif=1");
    }
    if (access(tool, X_OK) != 0) {
        serve_channel(c, number, audio, 0);            /* no converter here: the plain channel is better than nothing */
        return;
    }
    if (gpu)
        borrow_library_path();
    {
        /* Ask the HDHomeRun for the channel first, so that a channel with no signal is refused at once
         * instead of leaving the TV's player waiting on a stream that never starts. */
        /* as large as box_get's own buffer: whatever of the stream arrived together with the HDHomeRun's
         * reply must all be kept, or the stream goes on with a piece missing and every packet after it
         * is out of step */
        unsigned char probe[4096];
        int have = 0, status = 0, ps = -1;
#ifdef TVGPU_DEBUG_TOOLS
        /* For looking at a recording through the whole of Live TV (a 59.94 clip on a 50 Hz network, say):
         * if the file TEST_CLIP exists, holding "<path of a transport stream> <h264 or mpeg2>", the next
         * channel asked for in the default mode is that recording instead, once: the note is removed as
         * it is taken, so the page's own retry afterwards goes back to the real channel. The converter
         * is told to read it at the speed it would be broadcast. */
        if (gpu == 2 && hw_wanted) {
            FILE *note = fopen(TEST_CLIP, "r");
            if (note) {
                char path[160] = "";
                if (fscanf(note, "%159s %7s", path, clip_codec) >= 1 && (ps = open(path, O_RDONLY)) >= 0) {
                    status = 200;
                    clip_playing = 1;
                    box_resource[0] = 0;            /* no tuner is serving this */
                    fprintf(stderr, "relay: playing the recording %s in place of channel %s, once\n", path, number);
                }
                fclose(note);
                unlink(TEST_CLIP);
            }
        }
#endif
        if (ps < 0) {
            box_quick = number;
            ps = box_get(5004, url + strlen("http://") + strlen(box) + strlen(":5004"), probe, sizeof(probe), &have, &status);
            box_quick = NULL;
        }
        t_data = now();
        if (ps >= 0 && status == 200 && gpu == 2 && hw_wanted) {
            /* hardware decoding: this very connection feeds the converter (see "subtitles" above); kept
             * on a high descriptor number, out of the way of the pipes set up below */
            src_sock = fcntl(ps, F_DUPFD, 40);
            memcpy(src_first, probe, have);
            src_have = have;
        }
        if (ps >= 0)
            close(ps);
        if (ps < 0 || status != 200) {
            /* the caller is told why, in the HDHomeRun's own words where it gave any */
            char reply[320];
            snprintf(reply, sizeof(reply), "HTTP/1.1 503 No signal\r\nAccess-Control-Allow-Origin: *\r\nContent-Type: text/plain\r\nConnection: close\r\n\r\n%s\n",
                     /* no reply to the channel request, yet the HDHomeRun itself answers: a channel with nothing on it */
                     ps >= 0 || ps == -2 ? (box_reason[0] ? box_reason : "no signal on this channel") : box_alive(box, 400) ? "no signal on this channel" : "no answer from the HDHomeRun");
            say(c, reply);
            return;
        }
    }
    if (say(c, "HTTP/1.1 200 OK\r\nAccess-Control-Allow-Origin: *\r\nContent-Type: video/mpeg\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n") < 0)
        return;
    nul = open("/dev/null", O_RDWR);
    dup2(c, 1);
    if (nul >= 0) {
        dup2(nul, 0);
        dup2(nul, 2);
    }
#define ARG(a) argv[n++] = (a)
    ARG("ffmpeg"); ARG("-nostdin"); ARG("-loglevel"); ARG("error"); ARG("-fflags"); ARG("+nobuffer");
    /* How long the converter may look at the stream before starting. A live stream comes no faster than
     * it is broadcast, so every part of a second spent looking is a part of a second of black screen.
     * Passing compressed pictures on (hardware decoding) needs nothing from the look but the list of
     * tracks, so it is kept to a fifth of a second and the picture rate is not measured: that took a
     * channel's start from about 2.7 seconds to about 1.7. Decoding here needs more: a channel joined
     * between two of its sequence headers (MPEG-2 SD sends them up to a second or more apart) left the
     * decoder without a picture size, and it then refused every picture, for a black screen. */
    if (gpu == 2 && hw_wanted) {
        ARG("-fpsprobesize"); ARG("0");
        ARG("-analyzeduration"); ARG("200000"); ARG("-probesize"); ARG("200000");
    } else {
        ARG("-analyzeduration"); ARG("2500000"); ARG("-probesize"); ARG("2500000");
    }
    if (clip_playing) {
        ARG("-readrate"); ARG("1");                 /* a file: at the speed of a broadcast */
    }
    ARG("-i"); ARG(url);
    if (gpu == 2) {
        /* Direct display: the graphics helper shows the pictures itself and plays the sound, timing one
         * against the other. Two outputs: a token stream of small blank frames to the caller (so that
         * closing the request ends everything), and the decoded sound with its times to the helper, over
         * a pipe the helper inherits as file descriptor 4 (this end is 3). */
        int pfd[2];
        if (pipe(pfd) == 0) {
            int w = fcntl(pfd[1], F_DUPFD, 20), r = fcntl(pfd[0], F_DUPFD, 20);
            /* Room for many seconds of sound. The helper, which reads this pipe, is only started when the
             * first picture has been decoded, and sound arrives before that (broadcasts send it about a
             * second apart from its picture, and decoding waits for a full picture). With the usual small
             * pipe the converter filled it, stopped to wait for a reader that did not exist yet, and so
             * never reached the first picture. */
            fcntl(w, 1031 /* F_SETPIPE_SZ */, 4 * 1024 * 1024);
            close(pfd[0]);
            close(pfd[1]);
            dup2(w, 3);
            dup2(r, 4);
            close(w);
            close(r);
            setenv("TVGPU_AUDIO_FD", "4", 1);
        }
        {
            /* what the converter and helper say goes to a small file (in memory, rewritten at every start),
             * since this mode is new and a black screen needs explaining */
            int lf = open("/tmp/hdhr-direct.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (lf >= 0) {
                dup2(lf, 2);
                if (lf > 4)
                    close(lf);
            }
            setenv("TVGPU_TIMES", "1", 1);
            {
                /* the first line of the log: how long the HDHomeRun took to start sending, and the time of
                 * day, so the helper's own "start:" notes can be read against it */
                struct timespec wall;
                struct tm tm;
                clock_gettime(CLOCK_REALTIME, &wall);
                localtime_r(&wall.tv_sec, &tm);
                fprintf(stderr, "relay: note %02d:%02d:%02d.%03d start: the HDHomeRun began sending %.0f ms after the request; starting the helper and converter %.0f ms after it\n",
                        tm.tm_hour, tm.tm_min, tm.tm_sec, (int)(wall.tv_nsec / 1000000), (t_data - t_request) * 1000.0, (now() - t_request) * 1000.0);
            }
            if (enhance_wanted)
                setenv("TVGPU_ENHANCE", "1", 1);        /* the helper's extra picture passes for SD (enh=1) */
            else
                unsetenv("TVGPU_ENHANCE");
            if (enhance_path && strstr(enhance_path, "a4k=1"))
                setenv("TVGPU_A4K", "1", 1);            /* the animation effect (Anime4K), for SD */
            else
                unsetenv("TVGPU_A4K");
            pass_number("nr", "TVGPU_NR");
            pass_number("range", "TVGPU_NR_RANGE");
            pass_number("sharp", "TVGPU_SHARP");
            pass_number("deint", "TVGPU_DEINT");
            pass_number("edge", "TVGPU_EDGE");
            pass_number("matrix", "TVGPU_MATRIX");
            pass_number("shape", "TVGPU_SHAPE");        /* 43: a 4:3 programme, shown with black bars at the sides */
        }
        if (hw_wanted) {
            /* Hardware decoding: the converter only takes the stream apart. The compressed pictures go
             * untouched, with their times, to the helper over a second pipe (this end 5, the helper's 6);
             * the helper, started here, gives them to the TV's decoder. The caller gets the sound track
             * as its token stream. */
            static char wide[12], high[12], src_w[12] = "0", src_h[12] = "0";   /* 0 0: the helper asks the decoder for the size */
            const char *sp = enhance_path ? strstr(enhance_path, "&src=") : NULL;
            const char *codec = clip_playing ? (clip_codec[0] ? clip_codec : "h264") : enhance_path && strstr(enhance_path, "&codec=mpeg2") ? "mpeg2" : "h264";
            if (sp) {                               /* the source's size, if the caller is sure of it: src=720x576 */
                int sw = atoi(sp + 5), sh = strchr(sp + 5, 'x') ? atoi(strchr(sp + 5, 'x') + 1) : 0;
                if (sw >= 320 && sw <= 1920 && sh >= 240 && sh <= 1080) {
                    snprintf(src_w, sizeof(src_w), "%d", sw);
                    snprintf(src_h, sizeof(src_h), "%d", sh);
                }
            }
            int vfd[2];
            pid_t helper;
            if (pipe(vfd) != 0)
                return;
            {
                int w = fcntl(vfd[1], F_DUPFD, 20), r = fcntl(vfd[0], F_DUPFD, 20);
                fcntl(w, 1031 /* F_SETPIPE_SZ */, 4 * 1024 * 1024);
                close(vfd[0]);
                close(vfd[1]);
                dup2(w, 5);
                dup2(r, 6);
                close(w);
                close(r);
            }
            snprintf(wide, sizeof(wide), "%d", width);
            snprintf(high, sizeof(high), "%d", height);
            helper = fork();
            if (helper == 0) {
                close(3);
                close(5);
                dup2(2, 1);                         /* what the libraries print goes to the log, not the caller */
                setenv("TVGPU_VIDEO_FD", "6", 1);
                if (src_sock >= 0)
                    close(src_sock);
                execl(getenv("HDHR_HELPER") ? getenv("HDHR_HELPER") : "/APPS/hdhr/tvgpu-helper", "tvgpu-helper", "hw", wide, high, src_w, src_h, codec, (char *)NULL);
                _exit(127);
            }
            close(4);
            close(6);
            if (helper < 0)
                return;
            ARG("-map"); ARG("0:v:0"); ARG("-c:v"); ARG("copy"); ARG("-f"); ARG("tvpcm"); ARG("pipe:5");
            ARG("-map"); ARG(amap); ARG("-c:a"); ARG("pcm_s16le"); ARG("-ar"); ARG("48000"); ARG("-ac"); ARG("2");
            ARG("-f"); ARG("tvpcm"); ARG("pipe:3");
            /* What the caller receives only shows that the channel is alive (the page counts the bytes and
             * throws them away). It is the sound again, decoded and made small. Passing the compressed sound
             * on instead needed its sample rate known before anything started, which a short look at the
             * stream does not always find: the converter then gave up on the whole channel. */
            ARG("-map"); ARG(amap); ARG("-c:a"); ARG("pcm_s16le"); ARG("-ar"); ARG("8000"); ARG("-ac"); ARG("1");
            ARG("-flush_packets"); ARG("1");
            ARG("-f"); ARG("tvpcm"); ARG("pipe:1");
            if (src_sock >= 0) {
                /* the stream comes through this process, which reads the subtitles out of it */
                int in[2], inr, inw, i;
                pid_t conv;
                if (pipe(in) != 0)
                    return;
                inr = fcntl(in[0], F_DUPFD, 50);
                inw = fcntl(in[1], F_DUPFD, 50);
                close(in[0]);
                close(in[1]);
                for (i = 0; i < n; i++)
                    if (argv[i] == url)
                        argv[i] = "pipe:0";
                ARG("-copyts");                     /* times as the stream has them: the subtitles carry the same */
                argv[n] = NULL;
                conv = fork();
                if (conv == 0) {
                    dup2(inr, 0);
                    close(inr);
                    close(inw);
                    close(src_sock);
                    execv(tool, (char *const *)argv);
                    _exit(127);
                }
                /* only the converter and the helper hold the pipes and the caller's connection from here on,
                 * so that each sees the other go */
                close(inr);
                close(1);
                close(3);
                close(5);
                close(c);
                if (conv > 0)
                    pump_stream(src_sock, inw, src_first, src_have, number, audio < 0 || audio > 7 ? 0 : audio);
                close(inw);
                close(src_sock);
                _exit(0);
            }
            argv[n] = NULL;
            execv(tool, (char *const *)argv);
            return;
        }
        ARG("-map"); ARG("0:v:0"); ARG("-vf"); ARG(vf);
        ARG("-c:v"); ARG("mpeg2video"); ARG("-b:v"); ARG("200k"); ARG("-g"); ARG("25");
        ARG("-muxdelay"); ARG("0"); ARG("-muxpreload"); ARG("0"); ARG("-flush_packets"); ARG("1");
        ARG("-f"); ARG("mpegts"); ARG("pipe:1");
        ARG("-map"); ARG(amap); ARG("-c:a"); ARG("pcm_s16le"); ARG("-ar"); ARG("48000"); ARG("-ac"); ARG("2");
        ARG("-f"); ARG("tvpcm"); ARG("pipe:3");
        argv[n] = NULL;
        execv(tool, (char *const *)argv);
        return;
    }
    ARG("-map"); ARG("0:v:0"); ARG("-map"); ARG(amap); ARG("-vf"); ARG(vf);
    if (gpu) {
        /* the TV's hardware H.264 encoder (src/tvenc.c): about a tenth of the bits of the MPEG-2 below
         * for the same picture, at a fraction of the processor time, here and in the TV's player */
        ARG("-c:v"); ARG("h264_tvenc"); ARG("-b:v"); ARG("16M"); ARG("-g"); ARG("25");
    } else {
        ARG("-c:v"); ARG("mpeg2video"); ARG("-threads"); ARG("4"); ARG("-g"); ARG("1");
        ARG("-b:v"); ARG(rate); ARG("-maxrate"); ARG(peak); ARG("-bufsize"); ARG(buf);
    }
    ARG("-c:a"); ARG("copy");
    ARG("-muxdelay"); ARG("0"); ARG("-muxpreload"); ARG("0"); ARG("-flush_packets"); ARG("1");
    ARG("-f"); ARG("mpegts"); ARG("pipe:1");
#undef ARG
    argv[n] = NULL;
    execv(tool, (char *const *)argv);
}

/* ---- subtitles ----
 *
 * These broadcasts carry subtitles as teletext, in the channel's own stream (relay/subs.c reads them).
 * To get at them, in hardware-decoding mode the stream does not go from the HDHomeRun straight to the
 * converter: this process reads it and passes every byte on to the converter's input, looking at the
 * teletext packets on the way. (The connection opened to check the channel is the one that is used, so
 * the HDHomeRun is asked for the channel only once.)
 *
 * A subtitle is read about a second before its picture is shown, so each one waits here until the
 * picture with its time stamp is on screen. The graphics helper says what it is showing in
 * /dev/shm/tvgpu-clock ("<stream time in microseconds> <processor clock in ms>", rewritten a few times
 * a second); the converter is run with -copyts so that those times are the stream's own, the same ones
 * the subtitles carry. If the helper gives no clock, a subtitle is shown 1.2 s after it was read, which
 * is about right. What should be on screen now is kept in /dev/shm/hdhr-subs.json for the page to ask
 * for ("/subs").
 */
#define SUBS_FILE "/dev/shm/hdhr-subs.json"
#define SHAPE_FILE "/dev/shm/hdhr-shape.json"       /* the playing programme's stated shape, for the page ("/shape") */
#define PAGE_FILE "/dev/shm/hdhr-page.json"         /* what the page is showing, for button tests (not in a release) */
#define TRACKS_FILE "/dev/shm/hdhr-tracks.json"     /* the playing channel's sound tracks, for the page ("/tracks") */
#define RX_FILE "/dev/shm/hdhr-reception.json"      /* how well the playing channel is being received ("/reception") */
static int trim_packet(struct trim *t, const unsigned char *p, unsigned char *out);
static struct { long long pts; double at; char json[2600]; } subq[24];
static int subq_n, sub_seq;

static double mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

static void sub_publish(const char *json)
{
    FILE *f = fopen(SUBS_FILE ".tmp", "w");
    if (!f)
        return;
    fprintf(f, "{\"seq\":%d,\"sub\":%s}\n", ++sub_seq, json);
    fclose(f);
    rename(SUBS_FILE ".tmp", SUBS_FILE);
}

static void sub_got(void *user, const struct subs_page *page)
{
    (void)user;
    if (subq_n == 24) {                             /* far behind: let the oldest go */
        memmove(&subq[0], &subq[1], sizeof(subq[0]) * 23);
        subq_n = 23;
    }
    subq[subq_n].pts = page->pts;
    subq[subq_n].at = mono_ms();
    if (subs_json(page, subq[subq_n].json, sizeof(subq[subq_n].json)) < 0)
        return;
    subq_n++;
}

/* shows the subtitles whose moment has come */
static void sub_tick(void)
{
    static double read_at, clk_mono;
    static long long clk_pts;
    static int have;
    double t = mono_ms();
    if (!subq_n)
        return;
    if (t - read_at > 100.0) {
        char line[64];
        int fd = open("/dev/shm/tvgpu-clock", O_RDONLY), n;
        read_at = t;
        have = 0;
        if (fd >= 0) {
            n = read(fd, line, sizeof(line) - 1);
            close(fd);
            if (n > 0) {
                line[n] = 0;
                if (sscanf(line, "%lld %lf", &clk_pts, &clk_mono) == 2 && t - clk_mono < 1500.0 && t - clk_mono > -100.0)
                    have = 1;
            }
        }
    }
    while (subq_n) {
        long long due_us = subq[0].pts >= 0 ? subq[0].pts * 100 / 9 : -1;
        long long now_us = clk_pts + (long long)((t - clk_mono) * 1000.0);
        int due;
        if (have && due_us >= 0 && due_us - now_us < 20000000 && due_us - now_us > -20000000)
            due = due_us <= now_us;
        else
            due = t - subq[0].at >= 1200.0;         /* no clock to go by */
        if (!due)
            break;
        sub_publish(subq[0].json);
        memmove(&subq[0], &subq[1], sizeof(subq[0]) * (subq_n - 1));
        subq_n--;
    }
}

/* the programme's own statement of its shape (4:3 or 16:9), written down whenever it changes */
static void shape_got(void *user, const struct shape_info *info)
{
    char json[300];
    FILE *f;
    (void)user;
    if (shape_json(info, json, sizeof(json)) < 0 || !(f = fopen(SHAPE_FILE ".tmp", "w")))
        return;
    fprintf(f, "%s\n", json);
    fclose(f);
    rename(SHAPE_FILE ".tmp", SHAPE_FILE);
}

/* ---- programme information from the stream being watched ----
 *
 * The HDHomeRun leaves the programme information (packet numbers 0x12, and the clock on 0x14) out of an
 * ordinary channel stream, so reading it would otherwise take a second tuner. Its control port can be
 * asked to let those packets through on the tuner already in use (relay/hdhrctl.c,
 * docs/hdhomerun-control.md). So when a channel starts, a small process of its own asks
 * for that, off to the side so the picture never waits on it, and leaves a note saying which
 * frequency is being watched. The pump then reads the information as it goes by, takes those packets
 * out again before the converter, and keeps the now-and-next files of every channel on the frequency up
 * to date. A request for now-and-next on that frequency then needs no tuner at all. If the control port
 * says no, nothing is lost: the stream plays as before and the spare-tuner way is still there. */
#define NN_PLAYING "/tmp/hdhr-nownext/.playing"     /* "<pid of the pump> <frequency>": programme information is flowing */
#define NN_LINEUP "/tmp/hdhr-nownext/.lineup"       /* the HDHomeRun's channel list with tuning details, kept for a day */
#define NN_BUSY "/tmp/hdhr-nownext/.busy"           /* exists for the moment a tuner's lock is open: see borrow_wait() */
#define NN_LOCK "/tmp/hdhr-nownext/.lock"           /* "<tuner> <key>": a tuner we have locked, to be released */
#define SCHED_DIR "/tmp/hdhr-schedule"              /* one file a channel: its programmes for the coming hours */
#define SCHED_HOURS 14

/* Takes our lock off the tuner noted in the file, if there is one. To let programme information through,
 * the tuner's lock has to be forced open and set again with a key of ours (relay/hdhrctl.h says why),
 * and a lock of ours left on an idle tuner would keep the HDHomeRun from giving that tuner to anyone.
 * So this is called wherever a stream of ours can have ended: by the pump, by the main process when a
 * viewer has gone (the pump may have been stopped outright), and when the relay starts and stops. */
static void info_release(void)
{
    char tuner[16] = "";
    unsigned long key = 0;
    FILE *f = fopen(NN_LOCK, "r");
    if (!f)
        return;
    if (fscanf(f, "%15s %lu", tuner, &key) == 2 && key && !strncmp(tuner, "tuner", 5) && box[0])
        hdhrctl_release(box, tuner, key, 350);
    fclose(f);
    unlink(NN_LOCK);
    unlink(NN_PLAYING);
}
static int lineup_load(char *lineup, int room, int fetch);
static int lineup_find(const char *lineup, const char *number, char *freq, size_t freq_room, char *prog, size_t prog_room);
static void nn_store(const eit_t *e, const char *lineup, const char *want_freq);
static void sched_store(const eit_t *e, const char *lineup, const char *want_freq);

/* Between forcing a tuner's lock open and setting our own, a few hundredths of a second, the HDHomeRun
 * would hand that tuner to the next caller and cut the viewer's stream off. Our own borrowing of a spare
 * tuner (for now-and-next or the schedule of another channel) must not be that caller, so it waits here
 * while the note exists. A note older than three seconds is from a process that died: ignored. */
static void borrow_wait(void)
{
    struct stat st;
    int tries;
    for (tries = 0; tries < 60 && stat(NN_BUSY, &st) == 0 && time(NULL) - st.st_mtime < 3; tries++)
        usleep(50000);
}

static void info_side(const char *number, pid_t pump)
{
    static char lineup[262144];
    char freq[24] = "", prog[24] = "", err[96] = "", tuner[sizeof(box_resource)];
    static const unsigned pids[] = { 0x12, 0x14 };
    unsigned long key = ((unsigned long)getpid() * 2654435761ul + (unsigned long)time(NULL)) % 0x7FFFFFF0ul + 1;
    FILE *f;
    alarm(20);                                      /* never left behind */
    snprintf(tuner, sizeof(tuner), "%s", box_resource);    /* kept: the next request to the HDHomeRun replaces it */
    if (strncmp(tuner, "tuner", 5))
        return;
    usleep(300000);                                 /* let the channel's own start go first */
    mkdir("/tmp/hdhr-nownext", 0755);
    if (lineup_load(lineup, sizeof(lineup), 1) <= 0 || !lineup_find(lineup, number, freq, sizeof(freq), prog, sizeof(prog)))
        return;
    if (kill(pump, 0) != 0)
        return;                                     /* the channel was changed again already */
    /* the note first, so that the lock can be taken off whatever happens to this process next */
    if (!(f = fopen(NN_LOCK ".tmp", "w")))
        return;
    fprintf(f, "%s %lu\n", tuner, key);
    fclose(f);
    rename(NN_LOCK ".tmp", NN_LOCK);
    /* said before it is true, so that a question about this frequency waits for the stream's answer
     * and does not go borrowing a tuner at the very moment this one's lock is open */
    if ((f = fopen(NN_PLAYING ".tmp", "w"))) {
        fprintf(f, "%d %s\n", (int)pump, freq);
        fclose(f);
        rename(NN_PLAYING ".tmp", NN_PLAYING);
    }
    if ((f = fopen(NN_BUSY, "w")))
        fclose(f);
    usleep(120000);                                 /* a borrow that began just before the note has its tuner by now */
    if (hdhrctl_add_pids(box, tuner, pids, 2, key, err, sizeof(err), 350) != 0) {
        unlink(NN_BUSY);
        fprintf(stderr, "relay: programme information not added to this stream: %s\n", err[0] ? err : "no answer from the control port");
        info_release();
        return;
    }
    unlink(NN_BUSY);
    if (kill(pump, 0) != 0) {                       /* gone while we asked: nothing may stay locked */
        info_release();
        return;
    }
    fprintf(stderr, "relay: programme information is coming with this stream (%s)\n", tuner);
}

/* ---- how well the channel is being received ----
 *
 * The HDHomeRun's signal figures can all read 100% while pieces of the broadcast are being lost. What
 * shows the loss is the stream itself: every packet of a track carries a counter that goes up by one,
 * so a packet that never arrived leaves a step in the count, and a packet the tuner could not make out
 * comes marked as damaged. Both are counted here as the stream passes, a second at a time, and the page
 * is told how many there were in the last minute ("/reception"). A count of none while the picture
 * stutters means the fault is not in the reception.
 */
static struct {
    signed char last[8192];                         /* each track's last counter, -1 before its first packet */
    unsigned short per_second[60];
    long second;                                    /* the second per_second[second % 60] belongs to */
    unsigned long total;
    unsigned short by[8192];                        /* how many on each track since the channel began */
    long told_minute, told_at;
    char number[16];
    char sound[96];                                 /* the sound guard's own account of itself, for finding faults in it */
} rx;

static void rx_tell(long sec)
{
    FILE *f;
    long minute = 0;
    int i;
    for (i = 0; i < 60; i++)
        minute += rx.per_second[i];
    if (minute == rx.told_minute && rx.told_at)
        return;
    if (!(f = fopen(RX_FILE ".tmp", "w")))
        return;
    fprintf(f, "{\"channel\":\"%s\",\"minute\":%ld,\"total\":%lu,\"tracks\":{", rx.number, minute, rx.total);
    {
        int shown = 0;                              /* which tracks they were on, for finding out why */
        for (i = 0; i < 8192 && shown < 12; i++)
            if (rx.by[i])
                fprintf(f, "%s\"%d\":%u", shown++ ? "," : "", i, rx.by[i]);
    }
    fprintf(f, "},\"sound\":\"%s\"}\n", rx.sound);
    fclose(f);
    rename(RX_FILE ".tmp", RX_FILE);
    rx.told_minute = minute;
    rx.told_at = sec;
}

/* moves on to the second `sec`, forgetting what is more than a minute old */
static void rx_second(long sec)
{
    if (sec == rx.second)
        return;
    if (sec - rx.second >= 60 || sec < rx.second)
        memset(rx.per_second, 0, sizeof(rx.per_second));
    else
        while (++rx.second < sec)
            rx.per_second[rx.second % 60] = 0;
    rx.second = sec;
    rx.per_second[sec % 60] = 0;
    rx_tell(sec);
}

static void rx_start(const char *number)
{
    memset(&rx, 0, sizeof(rx));
    memset(rx.last, -1, sizeof(rx.last));
    snprintf(rx.number, sizeof(rx.number), "%s", number ? number : "");
    rx.second = (long)now();
    rx_tell(rx.second);
}

static void rx_fault(int pid)
{
    rx.total++;
    if (rx.by[pid & 8191] < 65535)
        rx.by[pid & 8191]++;
    if (rx.per_second[rx.second % 60] < 65535)
        rx.per_second[rx.second % 60]++;
}

/* one packet that was not marked damaged: 1 if packets before it on its track are missing */
static int rx_packet(const unsigned char *p, int pid)
{
    int afc = (p[3] >> 4) & 3, cc = p[3] & 15, was = rx.last[pid], missing = 0;
    if (pid == 0x1FFF || !(afc & 1))
        return 0;                                   /* filler, or a packet that carries nothing: the count stands still */
    if (was >= 0 && cc != ((was + 1) & 15) && cc != was &&
        !((afc & 2) && p[4] > 0 && (p[5] & 0x80)))  /* a step the broadcaster announces is not a loss */
        missing = 1;
    rx.last[pid] = (signed char)cc;
    return missing;
}

/* ---- damaged sound ----
 *
 * When a packet of the sound track is lost, the decoder is handed a piece of sound with a hole in it, and
 * what it makes of that can be a burst of noise at full volume: a loud pop. Leaving out packets the tuner
 * marked as damaged does not prevent it, because the loss itself makes the hole.
 *
 * The sound comes in parcels, each stamped with its time. So the stretch that cannot be trusted is known
 * exactly: from the parcel the loss fell in (or from where the last whole parcel ended) to the first
 * parcel that begins after the loss. Those two times are written down for the helper (SOUND_FAULTS: one
 * line for each of the last few stretches, "<from> <to>" in millionths of a second, "to" -1 while it is
 * still open), before the packets concerned are passed on, and the helper plays silence for any sound
 * the decoder gives it from inside such a stretch. The converter is run with the stream's own times
 * ("-copyts"), so the helper's times and these are the same.
 */
#define SOUND_FAULTS "/dev/shm/hdhr-sound-faults"
/* Which track is the sound: the one being played, where the channel's table of tracks could be read
 * (sf.pid). Where it could not (a table too long for one packet), every track whose parcels are marked
 * as sound is watched, and a loss on any of them counts: reception faults hit them all together. */
static struct {
    int pid;                                        /* the sound track being played, -1 if not known */
    struct sf_track {
        int pid;
        long long last, before;                     /* the times of the last two parcels, in 90000ths; -1 unknown */
        long want, got;                             /* the last parcel's stated size, and how much of it has come */
        int open;                                   /* index + 1 of the stretch this track has open, or 0 */
    } track[8];
    int tracks;
    long long from[4], to[4];
    int n, marked;
} sf;
static void sf_account(void);

static void sf_write(void)
{
    FILE *f = fopen(SOUND_FAULTS ".tmp", "w");
    int i;
    if (!f)
        return;
    for (i = 0; i < sf.n; i++)
        fprintf(f, "%lld %lld\n", sf.from[i] * 100 / 9, sf.to[i] < 0 ? -1LL : sf.to[i] * 100 / 9);
    fclose(f);
    rename(SOUND_FAULTS ".tmp", SOUND_FAULTS);
}

static struct sf_track *sf_find(int pid)
{
    int i;
    for (i = 0; i < sf.tracks; i++)
        if (sf.track[i].pid == pid)
            return &sf.track[i];
    return NULL;
}

/* a loss on a sound track, noticed at this moment */
static void sf_lost(struct sf_track *t)
{
    long long from = t->last;
    int i;
    if (t->open || t->last < 0)
        return;
    /* the last parcel came whole: the doubt begins where it ended, a parcel's length after it began */
    if (t->want > 0 && t->got >= t->want && t->before >= 0 && t->last > t->before && t->last - t->before < 90000)
        from = t->last + (t->last - t->before);
    if (sf.n == 4) {
        memmove(sf.from, sf.from + 1, sizeof(sf.from[0]) * 3);
        memmove(sf.to, sf.to + 1, sizeof(sf.to[0]) * 3);
        sf.n = 3;
        for (i = 0; i < sf.tracks; i++)
            if (sf.track[i].open)
                sf.track[i].open--;                 /* 0: its stretch has been pushed out and is forgotten */
    }
    sf.from[sf.n] = from;
    sf.to[sf.n++] = -1;
    t->open = sf.n;
    sf.marked++;
    sf_write();
    sf_account();
}

/* one packet that was not marked damaged; `missing` if packets before it on its track were lost */
static void sf_packet(const unsigned char *p, int pid, int missing)
{
    int off = payload_at(p), start;
    struct sf_track *t;
    if ((sf.pid >= 0 && pid != sf.pid) || off < 0)
        return;
    t = sf_find(pid);
    start = (p[1] & 0x40) && off + 14 <= 188 && p[off] == 0 && p[off + 1] == 0 && p[off + 2] == 1;
    if (!t) {
        /* a track not seen before: taken on if this is the start of a parcel of sound */
        if (!start || sf.tracks == 8 || !(pid == sf.pid || (p[off + 3] >= 0xC0 && p[off + 3] <= 0xDF) || p[off + 3] == 0xBD))
            return;
        t = &sf.track[sf.tracks++];
        memset(t, 0, sizeof(*t));
        t->pid = pid;
        t->last = t->before = -1;
        sf_account();
    }
    if (missing)
        sf_lost(t);
    if (start && (p[off + 7] & 0x80)) {
        const unsigned char *b = p + off + 9;
        long long pts = ((long long)((b[0] >> 1) & 7) << 30) | ((long long)b[1] << 22) | ((long long)(b[2] >> 1) << 15) |
                        ((long long)b[3] << 7) | (b[4] >> 1);
        if (t->open) {
            sf.to[t->open - 1] = pts;
            t->open = 0;
            sf_write();
        }
        t->before = t->last;
        t->last = pts;
        t->want = ((p[off + 4] << 8) | p[off + 5]) ? 6 + ((p[off + 4] << 8) | p[off + 5]) : 0;
        t->got = 0;
    }
    t->got += 188 - off;
}

static void sf_account(void)
{
    int i, n = snprintf(rx.sound, sizeof(rx.sound), "playing %d, watching", sf.pid);
    for (i = 0; i < sf.tracks && n < (int)sizeof(rx.sound) - 12; i++)
        n += snprintf(rx.sound + n, sizeof(rx.sound) - n, " %d", sf.track[i].pid);
    snprintf(rx.sound + n, sizeof(rx.sound) - n, ", %d marked", sf.marked);
    rx.told_at = 0;                                 /* written again at the next second */
}

/* a packet marked as damaged: if it says it belongs to a sound track, that track has lost something */
static void sf_damaged(int pid)
{
    struct sf_track *t = sf_find(pid);
    if (t && (sf.pid < 0 || pid == sf.pid))
        sf_lost(t);
}

/* passes the HDHomeRun's stream on to the converter's input, reading the subtitles and the programme
 * information out on the way */
static void pump_stream(int from, int to, const unsigned char *first, int nfirst, const char *number, int audio)
{
    static unsigned char buf[188 * 512], out[188 * 512];
    static eit_t info;
    static char info_lineup[262144];
    char info_freq[24] = "", info_prog[24] = "";
    unsigned long info_seen = 0, damaged = 0;
    double info_at = 0, sched_at = 0;
    int info_ready = 0;
    static subs_t subs;
    static struct trim look;                        /* only to read the stream's table of tracks */
    static shape_t shape;
    int have = nfirst > (int)sizeof(buf) ? 0 : nfirst, told = 0;
    subs_init(&subs, 0, sub_got, NULL);
    memset(&look, 0, sizeof(look));
    look.pmt_pid = look.video_pid = -1;
    unlink(TRACKS_FILE);
    unlink(SHAPE_FILE);
    shape_init(&shape, 0, shape_got, NULL);
    memcpy(buf, first, have);
    sub_seq = 0;
    sub_publish("{\"pts\":-1,\"lines\":[]}");       /* nothing left over from the last channel */
    eit_init(&info);
    eit_schedule_want(&info, 0, SCHED_HOURS);       /* every service of the frequency, for the guide */
    rx_start(number);
    memset(&sf, 0, sizeof(sf));
    sf.pid = -1;
    unlink(SOUND_FAULTS);
    signal(SIGCHLD, SIG_IGN);                       /* the side process below is not waited for */
    if (fork() == 0) {
        close(from);
        close(to);
        info_side(number, getppid());
        _exit(0);
    }
    for (;;) {
        int whole, r;
        /* packets are 188 bytes and begin with 0x47. Should the stream ever be out of step with that,
         * it is put back in step here: everything below takes packets by position. */
        if (have >= 188 * 3 && !(buf[0] == 0x47 && buf[188] == 0x47 && buf[376] == 0x47)) {
            int o;
            for (o = 1; o < 188; o++)
                if (buf[o] == 0x47 && buf[o + 188] == 0x47 && (o + 376 >= have || buf[o + 376] == 0x47))
                    break;
            if (o == 188)
                o = have - have % 188 > 188 ? 188 : have;   /* no step found in this stretch: let it go by */
            else
                fprintf(stderr, "relay: the stream was %d bytes out of step; put back in step\n", o);
            memmove(buf, buf + o, have - o);
            have -= o;
        }
        whole = have - have % 188;
        if (whole) {
            /* the programme information is for us; the converter gets the stream without it */
            int k, n = 0, extra = 0;
            rx_second((long)now());
            for (k = 0; k < whole; k += 188) {
                int pid = ((buf[k + 1] & 0x1F) << 8) | buf[k + 2];
                /* A packet the tuner could not receive properly comes marked as damaged. Its contents are
                 * noise, and noise decoded as sound is a pop: it is left out (the gap it leaves is dealt
                 * with gently by the helper). */
                if (buf[k] == 0x47 && (buf[k + 1] & 0x80)) {
                    if (!extra)
                        memcpy(out, buf, n);
                    extra = 1;
                    rx_fault(pid);
                    sf_damaged(pid);
                    if (++damaged == 1 || damaged % 500 == 0)
                        fprintf(stderr, "relay: %lu packets the tuner marked as damaged have been left out\n", damaged);
                    continue;
                }
                if (buf[k] == 0x47) {
                    int missing = rx_packet(buf + k, pid);
                    if (missing)
                        rx_fault(pid);
                    sf_packet(buf + k, pid, missing);
                }
                if (buf[k] == 0x47 && (pid == 0x12 || pid == 0x14)) {
                    if (!extra)
                        memcpy(out, buf, n);        /* the first one in this lot: what came before it is kept */
                    extra = 1;
                    continue;
                }
                if (extra)
                    memcpy(out + n, buf + k, 188);
                n += 188;
            }
            if (write_all(to, extra ? out : buf, n) < 0) {
                fprintf(stderr, "relay: the converter stopped taking the stream\n");
                break;                              /* the converter has gone */
            }
            if (extra) {
                eit_feed_many(&info, buf, whole);
                /* every two seconds, if anything new came: what is on, for every channel of this frequency */
                if (info.sections != info_seen && now() - info_at > 2.0) {
                    if (!info_ready && lineup_load(info_lineup, sizeof(info_lineup), 0) > 0 &&
                        lineup_find(info_lineup, number, info_freq, sizeof(info_freq), info_prog, sizeof(info_prog)))
                        info_ready = 1;
                    if (info_ready && eit_get(&info, (unsigned)atoi(info_prog), 0)) {
                        nn_store(&info, info_lineup, info_freq);
                        info_seen = info.sections;
                        info_at = now();
                        /* the schedule comes round more slowly (the next half day is complete after about
                         * thirteen seconds): written at 15 s, and then every minute */
                        if (!sched_at)
                            sched_at = now() - 45.0;
                        if (now() - sched_at > 60.0) {
                            sched_store(&info, info_lineup, info_freq);
                            sched_at = now();
                        }
                    }
                }
            }
            subs_feed_many(&subs, buf, whole);
            shape_feed_many(&shape, buf, whole);
            if (!told) {                            /* which sound tracks the channel has: written down once */
                unsigned char scratch[188 * 3];
                int k;
                for (k = 0; k < whole && !look.ready; k += 188)
                    if (buf[k] == 0x47)
                        trim_packet(&look, buf + k, scratch);
                if (look.ready) {
                    FILE *f = fopen(TRACKS_FILE ".tmp", "w");
                    told = 1;
                    sf.pid = look.audio_count > 0 ? look.audio_pid[audio < look.audio_count ? audio : 0] : -1; sf_account();
                    if (f) {
                        fprintf(f, "{\"tracks\":[");
                        for (k = 0; k < look.audio_count; k++) {
                            const char *l = look.audio_lang[k];
                            int ok = l[0] >= 'a' && l[0] <= 'z' && l[1] >= 'a' && l[1] <= 'z' && l[2] >= 'a' && l[2] <= 'z';
                            fprintf(f, "%s{\"lang\":\"%s\",\"kind\":%d}", k ? "," : "", ok ? l : "", look.audio_kind[k]);
                        }
                        fprintf(f, "]}\n");
                        fclose(f);
                        rename(TRACKS_FILE ".tmp", TRACKS_FILE);
                    }
                }
            }
            memmove(buf, buf + whole, have - whole);
            have -= whole;
        }
        sub_tick();
        r = read(from, buf + have, sizeof(buf) - have);
        if (r <= 0) {
            fprintf(stderr, "relay: the HDHomeRun %s\n", r == 0 ? "closed the stream" : "sent nothing for eight seconds");
            break;
        }
        have += r;
    }
    unlink(SUBS_FILE);
    unlink(TRACKS_FILE);
    unlink(SHAPE_FILE);
    info_release();
}

static void serve_small(int c, const char *file, const char *otherwise);

/* one small JSON file as it is, or null */
static void details_file(char *out, size_t room, const char *file)
{
    int fd = open(file, O_RDONLY), n = 0;
    if (fd >= 0) {
        n = read(fd, out, room - 1);
        close(fd);
    }
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' '))
        n--;
    if (n <= 0 || out[0] != '{')
        n = snprintf(out, room, "null");
    out[n] = 0;
}

/* GET /details: everything the relay knows about the channel being watched, for the page's details
 * panel: the video as the stream describes it, the category the TV's player was told to use and why,
 * reception, the sound tracks, and in the direct mode the graphics helper's latest account of itself
 * (the last line of each kind from its log). */
static void serve_details(int c)
{
    static const char *const kinds[] = { "started:", "picture rate", "pictures shown", "effect", "refresh:" };
    static char log[65536], body[16384], shape[400], category[600], rx[600], tracks[600], media[600];
    char *last[5] = { 0 }, *p, *line;
    int fd, n = 0, k, len;
    details_file(shape, sizeof(shape), SHAPE_FILE);
    details_file(category, sizeof(category), CATEGORY_FILE);
    details_file(rx, sizeof(rx), RX_FILE);
    details_file(tracks, sizeof(tracks), TRACKS_FILE);
    details_file(media, sizeof(media), MEDIA_STATUS);
    if ((fd = open("/tmp/hdhr-direct.log", O_RDONLY)) >= 0) {
        off_t size = lseek(fd, 0, SEEK_END);
        lseek(fd, size > (off_t)sizeof(log) - 1 ? size - (off_t)sizeof(log) + 1 : 0, SEEK_SET);
        n = read(fd, log, sizeof(log) - 1);
        close(fd);
    }
    if (n < 0)
        n = 0;
    log[n] = 0;
    for (line = log; *line; line = p) {
        for (p = line; *p && *p != '\n' && *p != '\r'; p++)
            ;
        if (*p)
            *p++ = 0;
        for (k = 0; k < 5; k++)
            if (strstr(line, kinds[k]))
                last[k] = line;
    }
    len = snprintf(body, sizeof(body), "{\"shape\":%s,\"category\":%s,\"reception\":%s,\"tracks\":%s,\"media\":%s,\"helper\":[", shape, category, rx, tracks, media);
    for (k = 0; k < 5; k++) {
        const char *q;
        if (!last[k])
            continue;
        len += snprintf(body + len, sizeof(body) - len, "%s\"", body[len - 1] == '[' ? "" : ",");
        for (q = last[k]; *q && len < (int)sizeof(body) - 8; q++) {
            if (*q == '"' || *q == '\\')
                body[len++] = '\\';
            body[len++] = (unsigned char)*q < 32 ? ' ' : *q;
        }
        len += snprintf(body + len, sizeof(body) - len, "\"");
    }
    snprintf(body + len, sizeof(body) - len, "]}\n");
    say(c, "HTTP/1.1 200 OK\r\nAccess-Control-Allow-Origin: *\r\nContent-Type: application/json\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n");
    say(c, body);
}

static void serve_small(int c, const char *file, const char *otherwise)
{
    char body[3000];
    int fd = open(file, O_RDONLY), n = 0;
    if (fd >= 0) {
        n = read(fd, body, sizeof(body) - 1);
        close(fd);
    }
    if (n <= 0)
        n = snprintf(body, sizeof(body), "%s\n", otherwise);
    body[n] = 0;
    say(c, "HTTP/1.1 200 OK\r\nAccess-Control-Allow-Origin: *\r\nContent-Type: application/json\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n");
    say(c, body);
}

/* ---- now and next ----
 *
 * What is on a channel now, and what follows, read from the broadcast itself (relay/eit.c). The
 * HDHomeRun's ordinary channel stream leaves that information out; a whole frequency's stream has it,
 * for every service on the frequency. So a spare tuner is asked for the channel's frequency for a few
 * seconds (the HDHomeRun's own channel list gives the frequency and the service's number), and what is
 * learned is kept for every channel on that frequency, in small files, until the programme on now
 * ends. A request for a channel whose answer is still good costs nothing. If no tuner is free the
 * answer is simply "not known".
 */
#define NN_DIR "/tmp/hdhr-nownext"

/* a number or a quoted text value of `key` inside one flat JSON object [obj, end) */
static int json_field(const char *obj, const char *end, const char *key, char *out, size_t room)
{
    char find[48];
    const char *p;
    size_t n = 0;
    snprintf(find, sizeof(find), "\"%s\":", key);
    p = memmem(obj, end - obj, find, strlen(find));
    if (!p)
        return 0;
    p += strlen(find);
    while (p < end && *p == ' ')
        p++;
    if (p < end && *p == '"')
        for (p++; p < end && *p != '"' && n < room - 1; p++)
            out[n++] = *p;
    else
        while (p < end && n < room - 1 && ((*p >= '0' && *p <= '9') || *p == '.' || *p == '-'))
            out[n++] = *p++;
    out[n] = 0;
    return n > 0;
}

static void nn_reply(int c, int status, const char *body)
{
    char head[200];
    snprintf(head, sizeof(head), "HTTP/1.1 %d %s\r\nAccess-Control-Allow-Origin: *\r\nContent-Type: application/json\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n",
             status, status == 200 ? "OK" : "Not known");
    say(c, head);
    say(c, body);
}

/* The HDHomeRun's channel list with tuning details, as text. Kept in a file for a day, since it only
 * changes with a rescan. fetch = 0: only from the file. Returns its length, 0 if not to be had. */
static int lineup_load(char *lineup, int room, int fetch)
{
    struct stat st;
    int len = 0, have = 0, status = 0, r, s;
    FILE *f;
    if (stat(NN_LINEUP, &st) == 0 && time(NULL) - st.st_mtime < 86400 && (f = fopen(NN_LINEUP, "r"))) {
        len = (int)fread(lineup, 1, room - 1, f);
        fclose(f);
        lineup[len > 0 ? len : 0] = 0;
        if (len > 2)
            return len;
    }
    if (!fetch)
        return 0;
    s = box_get(80, "/lineup.json?tuning", (unsigned char *)lineup, room - 1, &have, &status);
    if (s < 0 || status != 200) {
        if (s >= 0)
            close(s);
        return 0;
    }
    len = have;
    while (len < room - 1 && (r = read(s, lineup + len, room - 1 - len)) > 0)
        len += r;
    close(s);
    lineup[len] = 0;
    mkdir(NN_DIR, 0755);
    if (len > 2 && (f = fopen(NN_LINEUP ".tmp", "w"))) {
        fwrite(lineup, 1, len, f);
        fclose(f);
        rename(NN_LINEUP ".tmp", NN_LINEUP);
    }
    return len;
}

/* a channel's frequency and service number from that list */
static int lineup_find(const char *lineup, const char *number, char *freq, size_t freq_room, char *prog, size_t prog_room)
{
    const char *obj, *end;
    char num[24];
    freq[0] = prog[0] = 0;
    for (obj = strchr(lineup, '{'); obj; obj = strchr(end, '{')) {
        end = strchr(obj, '}');
        if (!end)
            break;
        if (json_field(obj, end, "GuideNumber", num, sizeof(num)) && !strcmp(num, number)) {
            json_field(obj, end, "Frequency", freq, freq_room);
            json_field(obj, end, "ProgramNumber", prog, prog_room);
            break;
        }
    }
    return freq[0] && prog[0];
}

/* keeps what was learned, for every channel on the frequency, until the programme on now ends */
static void nn_store(const eit_t *e, const char *lineup, const char *want_freq)
{
    static char json[4096];
    const char *obj, *end;
    char file[96], tmp[104], num[24], freq[24], prog[24];
    FILE *f;
    mkdir(NN_DIR, 0755);
    for (obj = strchr(lineup, '{'); obj; obj = strchr(end, '{')) {
        const struct eit_event *on;
        long long expires = (long long)time(NULL) + 60;
        end = strchr(obj, '}');
        if (!end)
            break;
        if (!json_field(obj, end, "Frequency", freq, sizeof(freq)) || strcmp(freq, want_freq) ||
            !json_field(obj, end, "GuideNumber", num, sizeof(num)) || !json_field(obj, end, "ProgramNumber", prog, sizeof(prog)))
            continue;
        if (strchr(num, '/') || eit_json(e, (unsigned)atoi(prog), json, sizeof(json)) < 0)
            continue;
        on = eit_get(e, (unsigned)atoi(prog), 0);
        if (!on && !eit_get(e, (unsigned)atoi(prog), 1))
            continue;                               /* nothing known for it (yet): an older answer is left alone */
        if (on && on->start + on->duration > (long long)time(NULL) + 30)
            expires = on->start + on->duration;
        if (expires > (long long)time(NULL) + 4 * 3600)
            expires = (long long)time(NULL) + 4 * 3600;
        snprintf(file, sizeof(file), NN_DIR "/%s", num);
        snprintf(tmp, sizeof(tmp), "%s.tmp", file);
        if ((f = fopen(tmp, "w"))) {
            fprintf(f, "%lld\n%s\n", expires, json);
            fclose(f);
            rename(tmp, file);
        }
    }
}

/* the coming hours of every channel on the frequency, one file a channel */
static void sched_store(const eit_t *e, const char *lineup, const char *want_freq)
{
    static char json[65536];
    const char *obj, *end;
    char file[96], tmp[104], num[24], freq[24], prog[24];
    long long from = (long long)time(NULL) - 4 * 3600, to = (long long)time(NULL) + SCHED_HOURS * 3600;
    FILE *f;
    mkdir(SCHED_DIR, 0755);
    for (obj = strchr(lineup, '{'); obj; obj = strchr(end, '{')) {
        const struct eit_sched_event *one[1];
        int len;
        end = strchr(obj, '}');
        if (!end)
            break;
        if (!json_field(obj, end, "Frequency", freq, sizeof(freq)) || strcmp(freq, want_freq) ||
            !json_field(obj, end, "GuideNumber", num, sizeof(num)) || !json_field(obj, end, "ProgramNumber", prog, sizeof(prog)))
            continue;
        if (strchr(num, '/') || eit_schedule(e, (unsigned)atoi(prog), from, to, one, 1) < 1)
            continue;                               /* none for it: an older file is left alone */
        len = eit_schedule_json(e, (unsigned)atoi(prog), from, to, json, sizeof(json));
        if (len <= 0)
            continue;
        snprintf(file, sizeof(file), SCHED_DIR "/%s", num);
        snprintf(tmp, sizeof(tmp), "%s.tmp", file);
        if ((f = fopen(tmp, "w"))) {
            fwrite(json, 1, len, f);
            fclose(f);
            rename(tmp, file);
        }
    }
}

/* sends a kept schedule file if it is recent enough; 1 if sent */
static int sched_kept(int c, const char *number)
{
    static char json[65536];
    char file[96];
    struct stat st;
    int n;
    FILE *f;
    snprintf(file, sizeof(file), SCHED_DIR "/%s", number);
    if (stat(file, &st) != 0 || time(NULL) - st.st_mtime > 3 * 3600 || !(f = fopen(file, "r")))
        return 0;
    n = (int)fread(json, 1, sizeof(json) - 1, f);
    fclose(f);
    if (n <= 2)
        return 0;
    json[n] = 0;
    nn_reply(c, 200, json);
    return 1;
}

/* GET /schedule/<number>: what the broadcast says is on that channel over the coming hours. From the
 * file kept for it if that is under three hours old; while its frequency is being watched, from the
 * stream (a first answer takes about fifteen seconds); otherwise a spare tuner listens to the frequency
 * for ten seconds, which is long enough for nearly all of the next half day, and what it hears is kept
 * for every channel on it. With no tuner free the answer is "not known". */
static void serve_schedule(int c, const char *number)
{
    static char lineup[262144];
    static unsigned char buf[188 * 2048];
    static eit_t e;
    char path[96], want_freq[24] = "", want_prog[24] = "";
    unsigned char first[sizeof(buf)];
    int s, have = 0, status = 0, r, tries;
    double began;
    size_t k;
    for (k = 0; number[k]; k++)
        if (k > 14 || !((number[k] >= '0' && number[k] <= '9') || number[k] == '.')) {
            nn_reply(c, 400, "{}\n");
            return;
        }
    if (sched_kept(c, number))
        return;
    if (lineup_load(lineup, sizeof(lineup), 1) <= 0 || !lineup_find(lineup, number, want_freq, sizeof(want_freq), want_prog, sizeof(want_prog))) {
        nn_reply(c, 404, "{}\n");
        return;
    }
    {
        FILE *f = fopen(NN_PLAYING, "r");
        char freq[24] = "";
        int pump = 0;
        if (f) {
            if (fscanf(f, "%d %23s", &pump, freq) != 2)
                freq[0] = 0;
            fclose(f);
        }
        if (pump > 0 && !strcmp(freq, want_freq) && kill(pump, 0) == 0) {
            for (tries = 0; tries < 110 && kill(pump, 0) == 0; tries++) {
                usleep(100000);
                if (sched_kept(c, number))
                    return;
            }
            nn_reply(c, 404, "{}\n");               /* being watched, and it has no schedule to give */
            return;
        }
    }
    snprintf(path, sizeof(path), "/auto/ch%s?duration=11", want_freq);
    borrow_wait();
    s = box_get(5004, path, first, sizeof(first), &have, &status);
    if (s < 0 || status != 200) {
        if (s >= 0)
            close(s);
        nn_reply(c, 503, "{}\n");
        return;
    }
    eit_init(&e);
    eit_schedule_want(&e, 0, SCHED_HOURS);
    began = now();
    memcpy(buf, first, have);
    while (now() - began < 10.0) {
        int whole = have - have % 188;
        eit_feed_many(&e, buf, whole);
        memmove(buf, buf + whole, have - whole);
        have -= whole;
        r = read(s, buf + have, sizeof(buf) - have);
        if (r <= 0)
            break;
        have += r;
    }
    close(s);
    nn_store(&e, lineup, want_freq);                /* now and next came with it */
    sched_store(&e, lineup, want_freq);
    if (!sched_kept(c, number))
        nn_reply(c, 404, "{}\n");
}

/* an answer kept from before, if the programme it names is still on */
static int nn_kept(const char *number, char *json, int room)
{
    char file[96];
    long long expires = 0;
    int ok = 0;
    FILE *f;
    snprintf(file, sizeof(file), NN_DIR "/%s", number);
    if ((f = fopen(file, "r"))) {
        ok = fscanf(f, "%lld\n", &expires) == 1 && expires > (long long)time(NULL) && fgets(json, room, f) != NULL;
        fclose(f);
    }
    return ok;
}

static void serve_nownext(int c, const char *number)
{
    static char lineup[262144], json[4096];
    static unsigned char buf[188 * 2048];
    static eit_t e;
    char path[96], want_freq[24] = "", want_prog[24] = "";
    unsigned char first[sizeof(buf)];
    int s, have = 0, status = 0, r;
    double began;
    size_t k;

    for (k = 0; number[k]; k++)
        if (k > 14 || !((number[k] >= '0' && number[k] <= '9') || number[k] == '.')) {
            nn_reply(c, 400, "{}\n");
            return;
        }
    if (nn_kept(number, json, sizeof(json))) {
        nn_reply(c, 200, json);
        return;
    }
    /* this channel's frequency and service number */
    if (lineup_load(lineup, sizeof(lineup), 1) <= 0) {
        nn_reply(c, 503, "{}\n");
        return;
    }
    if (!lineup_find(lineup, number, want_freq, sizeof(want_freq), want_prog, sizeof(want_prog))) {
        nn_reply(c, 404, "{}\n");
        return;
    }
    {
        /* Is this frequency being watched right now, with its programme information coming through? Then
         * the answer is on its way from the stream itself (it takes a second or two after a channel
         * starts), and no tuner is borrowed. */
        FILE *f = fopen(NN_PLAYING, "r");
        char freq[24] = "";
        int pump = 0, tries;
        if (f) {
            if (fscanf(f, "%d %23s", &pump, freq) != 2)
                freq[0] = 0;
            fclose(f);
        }
        if (pump > 0 && !strcmp(freq, want_freq) && kill(pump, 0) == 0)
            for (tries = 0; tries < 40; tries++) {
                usleep(100000);
                if (nn_kept(number, json, sizeof(json))) {
                    nn_reply(c, 200, json);
                    return;
                }
            }
    }
    /* a few seconds of the whole frequency, on whichever tuner is free */
    snprintf(path, sizeof(path), "/auto/ch%s?duration=5", want_freq);
    borrow_wait();
    s = box_get(5004, path, first, sizeof(first), &have, &status);
    if (s < 0 || status != 200) {
        if (s >= 0)
            close(s);
        nn_reply(c, 503, "{}\n");               /* most likely: every tuner is in use */
        return;
    }
    eit_init(&e);
    began = now();
    memcpy(buf, first, have);
    for (;;) {
        int whole = have - have % 188;
        eit_feed_many(&e, buf, whole);
        memmove(buf, buf + whole, have - whole);
        have -= whole;
        /* enough: both programmes known for the wanted service, and a second and a half gone by, which
         * is long enough for the rest of the frequency's services to have come round as well */
        if (eit_get(&e, (unsigned)atoi(want_prog), 0) && eit_get(&e, (unsigned)atoi(want_prog), 1) && now() - began > 1.5)
            break;
        if (now() - began > 4.5)
            break;
        r = read(s, buf + have, sizeof(buf) - have);
        if (r <= 0)
            break;
        have += r;
    }
    close(s);
    nn_store(&e, lineup, want_freq);
    if (eit_json(&e, (unsigned)atoi(want_prog), json, sizeof(json)) < 0)
        strcpy(json, "{}");
    nn_reply(c, 200, json);
    say(c, "\n");
}

/* ---- more than one HDHomeRun ----
 *
 * "/devices.json" searches the home network and lists every HDHomeRun that answers, with the name and
 * model each gives of itself and which one is in use. "/device/<address>" (handled by the main process,
 * so that it takes effect for every later request) makes one of them the one in use and remembers it.
 */
static void serve_devices(int c)
{
    static char out[2400];
    char current[64], first[64] = "", page[1500], name[80], model[40], tuners[8];
    int i, n, len = 0;
    snprintf(current, sizeof(current), "%s", box);
    found_n = 0;
    collect_all = 1;
    box_discover(first, sizeof(first), NULL);
    collect_all = 0;
    len += snprintf(out + len, sizeof(out) - len, "{\"current\":\"%s\",\"devices\":[", current);
    for (i = 0; i < found_n && len < (int)sizeof(out) - 300; i++) {
        int s, have = 0, status = 0, r;
        snprintf(box, sizeof(box), "%s", found_ips[i]);    /* this process only: the answer is about each in turn */
        name[0] = model[0] = tuners[0] = 0;
        s = box_get(80, "/discover.json", (unsigned char *)page, sizeof(page) - 1, &have, &status);
        if (s >= 0) {
            n = have;
            while (n < (int)sizeof(page) - 1 && (r = read(s, page + n, sizeof(page) - 1 - n)) > 0)
                n += r;
            close(s);
            page[n] = 0;
            if (status == 200) {
                json_field(page, page + n, "FriendlyName", name, sizeof(name));
                json_field(page, page + n, "ModelNumber", model, sizeof(model));
                json_field(page, page + n, "TunerCount", tuners, sizeof(tuners));
            }
        }
        for (r = 0; name[r]; r++)                   /* nothing in a name may break the JSON */
            if (name[r] == '"' || name[r] == '\\' || (unsigned char)name[r] < 32)
                name[r] = ' ';
        for (r = 0; model[r]; r++)
            if (model[r] == '"' || model[r] == '\\' || (unsigned char)model[r] < 32)
                model[r] = ' ';
        len += snprintf(out + len, sizeof(out) - len, "%s{\"address\":\"%s\",\"name\":\"%s\",\"model\":\"%s\",\"tuners\":%d}",
                        i ? "," : "", found_ips[i], name, model, atoi(tuners));
    }
    snprintf(out + len, sizeof(out) - len, "]}\n");
    say(c, "HTTP/1.1 200 OK\r\nAccess-Control-Allow-Origin: *\r\nContent-Type: application/json\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n");
    say(c, out);
}

static void serve_box_json(int c, const char *page)
{
    static unsigned char buf[65536];
    int s, have = 0, status = 0, r;
    s = box_get(80, page, buf, sizeof(buf), &have, &status);
    if (s < 0 || status != 200) {
        say(c, "HTTP/1.1 502 No list\r\nAccess-Control-Allow-Origin: *\r\nContent-Type: text/plain\r\nConnection: close\r\n\r\nno answer\n");
        if (s >= 0)
            close(s);
        return;
    }
    say(c, "HTTP/1.1 200 OK\r\nAccess-Control-Allow-Origin: *\r\nContent-Type: application/json\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n");
    for (;;) {
        if (have && write_all(c, buf, have) < 0)
            break;
        r = read(s, buf, sizeof(buf));
        if (r <= 0)
            break;
        have = r;
    }
    close(s);
}

int main(int argc, char **argv)
{
    struct sockaddr_in a;
    int port = argc > 2 ? atoi(argv[2]) : 18555, idle = argc > 3 ? atoi(argv[3]) : 120;
    int l, one = 1, children = 0;
    pid_t viewer = 0;
    int film_done = 0;
    double last = now();
    if (argc < 2 || !argv[1][0] || !strcmp(argv[1], "auto")) {
        FILE *f = fopen(BOX_FILE, "r");            /* the address that worked last time, tried first */
        box_auto = 1;
        if (f) {
            if (fscanf(f, "%63s", box) != 1)
                box[0] = 0;
            fclose(f);
        }
        find_box(1);
    } else
        snprintf(box, sizeof(box), "%s", argv[1]);
    if (argc > 4 && !strcmp(argv[4], "keep"))
        film_control = 0;
    setpgid(0, 0);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, leave);
    signal(SIGINT, leave);
    signal(SIGHUP, leave);
    l = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(l, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(l, 8) < 0) {
        perror("hdhr-relay: listen");       /* most likely: one is already running, which is fine */
        return 1;
    }
    /* a lock of ours left on an idle tuner by an unclean end before (a power cut, say) is taken off */
    if (box[0])
        hdhrctl_release_stale(box, 8, 350);
    for (;;) {
        fd_set f;
        struct timeval tv = { 1, 0 };
        pid_t done;
        int c;
        while ((done = waitpid(-1, NULL, WNOHANG)) > 0) {
            if (done == media_pid) {                /* the media helper ended by itself */
                media_pid = 0;
                if (media_in >= 0)
                    close(media_in);
                media_in = -1;
                media_playing = 0;
                continue;
            }
            children--;
            if (done == viewer) {
                viewer = 0;
                info_release();                     /* in case its pump could not do it itself */
            }
        }
        if (media_playing && now() - media_seen > MEDIA_QUIET) {   /* the page went without saying so */
            media_send("stop\n");
            media_playing = 0;
        }
        if (children > 0)
            last = now();
        else if (now() - last > idle) {
            media_end();
            info_release();
            restore_chip();
#ifdef TVGPU_DEBUG_TOOLS
            unlink(PAGE_FILE);
#endif
            return 0;
        }
        FD_ZERO(&f);
        FD_SET(l, &f);
        if (select(l + 1, &f, NULL, NULL, &tv) <= 0)
            continue;
        c = accept(l, NULL, NULL);
        if (c < 0)
            continue;
        last = now();
        find_box(0);
        {
            char req[2048];
            struct timeval rt = { 5, 0 };
            int n = 0, r, is_channel, head_only, convert;
            char *path, *q;
            setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &rt, sizeof(rt));
            while (n < (int)sizeof(req) - 1 && (r = read(c, req + n, sizeof(req) - 1 - n)) > 0) {
                n += r;
                req[n] = 0;
                if (strstr(req, "\r\n\r\n"))
                    break;
            }
            req[n] = 0;
            head_only = !strncmp(req, "HEAD ", 5);
            path = strchr(req, ' ');
            if (!path) {
                close(c);
                continue;
            }
            path++;
            if ((q = strpbrk(path, " \r\n")))
                *q = 0;
            convert = !strncmp(path, "/sd/", 4);
            is_channel = convert || !strncmp(path, "/ch/", 4);
            if (is_channel && !head_only && !film_done) {     /* once: later changes are the viewer's */
                film_detection(0);
                film_done = 1;
            }
            if (is_channel && !head_only) {
                broadcast_processing(0);                       /* whatever the last channel had set: the new one decides for itself */
                unlink(CATEGORY_FILE);
                unlink("/dev/shm/hdhr-shape.json");        /* SHAPE_FILE: no older channel's figures */
            }
            if (is_channel && !head_only && viewer > 0) {      /* one viewer: the old channel's tuner is let go first */
                /* ask it to stop; a converter that is stuck (waiting on a pipe, say) does not answer, so
                 * after a second and a half it is stopped outright */
                int waited;
                kill(viewer, SIGTERM);
                for (waited = 0; waited < 30 && waitpid(viewer, NULL, WNOHANG) == 0; waited++)
                    usleep(50000);
                if (waited == 30) {
                    kill(viewer, SIGKILL);
                    waitpid(viewer, NULL, 0);
                }
                children--;
                viewer = 0;
                info_release();
            }
            if (!is_channel)
                media_seen = now();                            /* the page is still there */
            if (!strncmp(path, "/mp/", 4)) {
                char line[400], number[16] = "", cat[48] = "", au[8] = "";
                const char *v;
                int k = 0;
                if (!strncmp(path, "/mp/play", 8) && (v = strstr(path, "ch="))) {
                    for (v += 3; k < 15 && ((*v >= '0' && *v <= '9') || *v == '.'); v++)
                        number[k++] = *v;
                    number[k] = 0;
                    if ((v = strstr(path, "cat=")))
                        for (v += 4, k = 0; k < 47 && ((*v >= 'A' && *v <= 'Z') || (*v >= 'a' && *v <= 'z') || (*v >= '0' && *v <= '9') || *v == '_'); v++)
                            cat[k++] = *v, cat[k] = 0;
                    if ((v = strstr(path, "audio=")))
                        snprintf(au, sizeof(au), "%d", atoi(v + 6));
                }
                if (number[0]) {
                    if (media_start() < 0)
                        say(c, "HTTP/1.1 503 No media player\r\nAccess-Control-Allow-Origin: *\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n{\"ok\":false}\n");
                    else {
                        snprintf(line, sizeof(line), "play http://127.0.0.1:%d/ch/%s?cat=%s&pre=%d%s%s\n", port, number, cat[0] ? cat : "none",
                                 (v = strstr(path, "pre=")) ? atoi(v + 4) : 2500,
                                 au[0] && atoi(au) > 0 ? "&audio=" : "", au[0] && atoi(au) > 0 ? au : "");
                        media_send(line);
                        media_playing = 1;
                        media_seen = now();
                        say(c, "HTTP/1.1 200 OK\r\nAccess-Control-Allow-Origin: *\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n{\"ok\":true}\n");
                    }
                } else if (!strcmp(path, "/mp/stop")) {
                    media_send("stop\n");
                    media_playing = 0;
                    say(c, "HTTP/1.1 200 OK\r\nAccess-Control-Allow-Origin: *\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n{\"ok\":true}\n");
                } else if (!strcmp(path, "/mp/state"))
                    serve_small(c, MEDIA_STATUS, media_pid > 0 ? "{\"state\":\"starting\"}" : "{\"state\":\"off\"}");
                else
                    say(c, "HTTP/1.1 404 Not found\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n");
                close(c);
                continue;
            }
#ifdef TVGPU_DEBUG_TOOLS
            /* What the page is showing, for tests that press buttons with nobody at the screen (saved
             * pictures show the video only, never the page). The test form of the page sends its state
             * here after every button and change; the latest is kept in a file and given back on request.
             *   GET /pagestate?s=<the state, percent-encoded>   keep this
             *   GET /pagestate                                  the latest kept */
            if (!strncmp(path, "/pagestate", 10) && (path[10] == 0 || path[10] == '?')) {
                const char *s = strstr(path, "?s=");
                if (s) {
                    char text[2048];
                    int o = 0;
                    FILE *f;
                    for (s += 3; *s && o < (int)sizeof(text) - 1; s++) {
                        if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
                            char hex[3] = { s[1], s[2], 0 };
                            text[o++] = (char)strtol(hex, NULL, 16);
                            s += 2;
                        } else
                            text[o++] = *s;
                    }
                    text[o] = 0;
                    if ((f = fopen(PAGE_FILE ".tmp", "w"))) {
                        fprintf(f, "%s\n", text);
                        fclose(f);
                        rename(PAGE_FILE ".tmp", PAGE_FILE);
                    }
                    say(c, "HTTP/1.1 200 OK\r\nAccess-Control-Allow-Origin: *\r\nContent-Type: text/plain\r\nConnection: close\r\n\r\nok\n");
                } else
                    serve_small(c, PAGE_FILE, "{}");
                close(c);
                continue;
            }
            /* the picture-chip switches: test builds only */
            if (!strncmp(path, "/chip/", 6)) {                 /* /chip/<pq or xc>/<NAME=VALUE> */
                char node[8] = "";
                const char *cmd = strchr(path + 6, '/');
                int r = -1;
                if (cmd && cmd - (path + 6) < (int)sizeof(node)) {
                    memcpy(node, path + 6, cmd - (path + 6));
                    r = chip_command(node, cmd + 1);
                }
                say(c, r == 0 ? "HTTP/1.1 200 OK\r\nAccess-Control-Allow-Origin: *\r\nContent-Type: text/plain\r\nConnection: close\r\n\r\nok\n"
                              : "HTTP/1.1 400 Bad command\r\nAccess-Control-Allow-Origin: *\r\nContent-Type: text/plain\r\nConnection: close\r\n\r\nrefused\n");
                close(c);
                continue;
            }
#endif
            if (!strncmp(path, "/device/", 8)) {             /* use this HDHomeRun from now on */
                const char *ip = path + 8;
                struct in_addr probe;
                int ok = strlen(ip) < 16 && strspn(ip, "0123456789.") == strlen(ip) && inet_pton(AF_INET, ip, &probe) == 1;
                if (ok) {
                    FILE *f;
                    snprintf(box, sizeof(box), "%s", ip);
                    box_checked = now();
                    if ((f = fopen(BOX_FILE, "w"))) {
                        fprintf(f, "%s\n", box);
                        fclose(f);
                    }
                }
                say(c, ok ? "HTTP/1.1 200 OK\r\nAccess-Control-Allow-Origin: *\r\nContent-Type: text/plain\r\nConnection: close\r\n\r\nok\n"
                          : "HTTP/1.1 400 Bad address\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n");
                close(c);
                continue;
            }
            if (!strcmp(path, "/status")) {
                char msg[200];
                snprintf(msg, sizeof(msg), "HTTP/1.1 200 OK\r\nAccess-Control-Allow-Origin: *\r\nContent-Type: text/plain\r\nConnection: close\r\n\r\nhdhr-relay for %s, %s\n",
                         box[0] ? box : "no HDHomeRun (none found on the network)", viewer > 0 ? "a channel is being watched" : "nothing is being watched");
                say(c, msg);
                close(c);
                continue;
            }
            {
                pid_t pid = fork();
                if (pid == 0) {
                    close(l);
                    if (media_in >= 0)
                        close(media_in);                       /* only the main process feeds the media helper */
                    signal(SIGTERM, SIG_DFL);
                    signal(SIGINT, SIG_DFL);
                    signal(SIGHUP, SIG_DFL);
                    /* A small request (a list, signal figures, now and next) is over in seconds. One that is
                     * not has stuck on something, and a stuck one counts as a caller for ever: the relay
                     * would never stop by itself. So each is given a minute at most. A channel has no such
                     * limit; it ends when its caller goes. */
                    if (!is_channel || head_only)
                        alarm(60);
                    if (is_channel) {
                        char number[16];
                        int k = 0, audio = 0;
                        const char *p = path + 4, *au = strstr(path, "audio=");
                        while (*p >= '0' && *p <= '9' && k < 15)
                            number[k++] = *p++;
                        number[k] = 0;
                        if (*p == '.' && k < 14) {              /* sub-channel numbers such as 7.1 */
                            number[k++] = *p++;
                            while (*p >= '0' && *p <= '9' && k < 15)
                                number[k++] = *p++;
                            number[k] = 0;
                        }
                        if (au)
                            audio = atoi(au + 6);
                        if (k && convert && !head_only) {
                            const char *sz = strstr(path, "size="), *sc = strstr(path, "scaler="), *wd = strstr(path, "width=");
                            const char *scaler = "lanczos";
                            if (sc && !strncmp(sc + 7, "bicubic", 7))
                                scaler = "bicubic";
                            else if (sc && !strncmp(sc + 7, "spline", 6))
                                scaler = "spline";
                            else if (sc && !strncmp(sc + 7, "bilinear", 8))
                                scaler = "bilinear";
                            enhance_wanted = strstr(path, "enh=1") != NULL;
                            enhance_path = path;
                            hw_wanted = strstr(path, "hw=1") != NULL;
                            /* only returns if the converter could not start */
                            serve_converted(c, number, audio, sz ? atoi(sz + 5) : 0, wd ? atoi(wd + 6) : 0, scaler,
                                            strstr(path, "direct=1") ? 2 : strstr(path, "gpu=1") != NULL);
                        }
                        else if (k) {
                            const char *cv = strstr(path, "cat=");
                            int ci = 0;
                            match_categories = cv && !strncmp(cv + 4, "match", 5);
                            preroll_ms = strstr(path, "pre=") ? atoi(strstr(path, "pre=") + 4) : 0;
                            if (preroll_ms > 5000)
                                preroll_ms = 5000;
                            hand_category[0] = 0;
                            if (cv && !match_categories) {               /* a name: letters, digits and _ only */
                                for (cv += 4; ci < (int)sizeof(hand_category) - 1 && ((*cv >= 'A' && *cv <= 'Z') || (*cv >= 'a' && *cv <= 'z') || (*cv >= '0' && *cv <= '9') || *cv == '_'); cv++)
                                    hand_category[ci++] = *cv;
                                hand_category[ci] = 0;
                            }
                            serve_channel(c, number, audio, head_only);
                        }
                        else
                            say(c, "HTTP/1.1 400 Bad channel\r\nConnection: close\r\n\r\n");
                    } else if (!strcmp(path, "/lineup.json"))
                        serve_box_json(c, "/lineup.json");
                    else if (!strcmp(path, "/discover.json"))          /* the HDHomeRun's own description of itself */
                        serve_box_json(c, "/discover.json");
                    else if (!strcmp(path, "/tuners.json"))            /* what each tuner is doing, and how good its signal is */
                        serve_box_json(c, "/status.json");
                    else if (!strncmp(path, "/nownext/", 9))            /* what is on a channel now, and what follows */
                        serve_nownext(c, path + 9);
                    else if (!strncmp(path, "/schedule/", 10))          /* what the broadcast says is on later */
                        serve_schedule(c, path + 10);
                    else if (!strcmp(path, "/devices.json"))            /* every HDHomeRun on the home network */
                        serve_devices(c);
                    else if (!strcmp(path, "/subs"))                    /* the subtitle that belongs on screen now */
                        serve_small(c, SUBS_FILE, "{\"seq\":0,\"sub\":{\"pts\":-1,\"lines\":[]}}");
                    else if (!strcmp(path, "/shape"))                   /* the playing programme's stated shape */
                        serve_small(c, SHAPE_FILE, "{}");
                    else if (!strcmp(path, "/details"))                 /* what is known about the picture, for testing */
                        serve_details(c);
                    else if (!strcmp(path, "/reception"))               /* reception faults in the last minute */
                        serve_small(c, RX_FILE, "{}");
                    else if (!strcmp(path, "/tracks"))                  /* the playing channel's sound tracks */
                        serve_small(c, TRACKS_FILE, "{\"tracks\":[]}");
                    else
                        say(c, "HTTP/1.1 404 Not found\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n");
                    close(c);
                    _exit(0);
                }
                if (pid > 0) {
                    children++;
                    if (is_channel && !head_only)
                        viewer = pid;
                }
            }
            close(c);
        }
    }
}
