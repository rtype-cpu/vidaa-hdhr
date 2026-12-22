/* Live TV HDHR as a program of its own, for launchers that start native apps (alvidaa's Lane 4).
 *
 * It does what the page (tile/tvplayer.template.html) does, without a web browser: starts the relay, asks
 * it for the channels, and draws the banner, lists and settings itself, in a see-through window over the
 * video plane. The picture and sound come from the same helper programs as with the page.
 *
 *   livetv <folder of the app> <folder for its settings>
 *
 * Built with -DHOST it runs on a PC instead, taking its buttons from a script and saving what it draws as
 * pictures (host.h), so that every screen can be checked without a TV.
 *
 * One thread does all the thinking and drawing. Each request to the relay runs in a thread of its own and
 * hands its answer back through a queue. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "draw.h"
#include "json.h"
#include "picture.h"

enum key { K_NONE, K_UP, K_DOWN, K_LEFT, K_RIGHT, K_OK, K_BACK, K_CHUP, K_CHDOWN, K_RED, K_GREEN, K_YELLOW, K_BLUE, K_SUBS, K_HOME, K_0, K_9 = K_0 + 9 };

#define WHITE 0xffffffff
#define GREY 0xffb8c0cc
#define GOLD 0xffffd24a
#define GREEN 0xff3ad06a
#define BLUE 0xff2f6fd0
#define PANEL 0xeb0c0e14

static volatile sig_atomic_t stop_asked;
static int dirty = 1, port = 18555;
static char app_dir[300] = ".", data_dir[300] = ".";

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static void note(const char *fmt, ...)
{
    va_list a;
    printf("[%lld] ", now_ms());
    va_start(a, fmt); vprintf(fmt, a); va_end(a);
    printf("\n");
}

/* ---- the screen and the remote: the TV's, or a stand-in on a PC ---- */
static int screen_open(void);
static void screen_show(struct box area);
static void screen_close(void);
static enum key next_key(void);                 /* K_NONE when there is no more for now */
static void wait_for_something(int ms);
static int wake_pipe[2] = { -1, -1 };

/* ---- asking the relay ---- */
typedef void (*answer_fn)(char *body, int arg); /* body NULL: no answer, or a refusal */
struct event { int kind, id, arg; answer_fn fn; char *body; struct event *next; };
enum { EV_ANSWER, EV_STARTED, EV_REFUSED, EV_ENDED, EV_NO_RELAY };
static struct event *queue_first, *queue_last;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static void post(int kind, int id, answer_fn fn, int arg, char *body)
{
    struct event *e = calloc(1, sizeof(*e));
    if (!e) { free(body); return; }
    e->kind = kind; e->id = id; e->fn = fn; e->arg = arg; e->body = body;
    pthread_mutex_lock(&lock);
    if (queue_last) queue_last->next = e; else queue_first = e;
    queue_last = e;
    pthread_mutex_unlock(&lock);
    if (write(wake_pipe[1], "", 1) < 0) { /* full: it is going to wake anyway */ }
}

static int relay_connect(int timeout_ms)
{
    struct sockaddr_in a;
    struct timeval tv = { timeout_ms / 1000, timeout_ms % 1000 * 1000 };
    int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) return -1;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) < 0) { close(s); return -1; }
    return s;
}
static int relay_ask(int s, const char *path)
{
    char req[512];
    int n = snprintf(req, sizeof(req), "GET %s HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n", path);
    return n < (int)sizeof(req) && send(s, req, n, MSG_NOSIGNAL) == n ? 0 : -1;
}

/* the answer's body, to be freed; NULL for no answer or a refusal. Waits: for threads only */
static char *relay_get(const char *path, int timeout)
{
    size_t have = 0, room = 65536;
    char *buf = malloc(room), *body = NULL, *cut;
    long long until = now_ms() + timeout;
    int s = buf ? relay_connect(timeout) : -1;
    if (s >= 0 && relay_ask(s, path) == 0) {
        ssize_t r;
        while (now_ms() < until && (r = read(s, buf + have, room - have - 1)) > 0) {
            have += r;
            if (have + 1 >= room) {
                char *more = room < 8000000 ? realloc(buf, room * 2) : NULL;
                if (!more) break;
                buf = more; room *= 2;
            }
        }
        buf[have] = 0;
        if (!strncmp(buf, "HTTP/1.", 7) && !strncmp(buf + 8, " 200", 4) && (cut = strstr(buf, "\r\n\r\n"))) body = strdup(cut + 4);
    }
    if (s >= 0) close(s);
    free(buf);
    return body;
}
struct ask { char path[256]; int timeout, arg; answer_fn fn; };
static void *ask_thread(void *v)
{
    struct ask *q = v;
    post(EV_ANSWER, 0, q->fn, q->arg, relay_get(q->path, q->timeout));
    free(q);
    return NULL;
}
static void thread_start(void *(*fn)(void *), void *arg)
{
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 256 * 1024);
    if (pthread_create(&t, &at, fn, arg)) note("no thread: %s", strerror(errno));
    pthread_attr_destroy(&at);
}
static void ask(answer_fn fn, int arg, int timeout, const char *fmt, ...)
{
    struct ask *q = calloc(1, sizeof(*q));
    va_list a;
    if (!q) return;
    va_start(a, fmt); vsnprintf(q->path, sizeof(q->path), fmt, a); va_end(a);
    q->fn = fn; q->arg = arg; q->timeout = timeout;
    thread_start(ask_thread, q);
}
static void ignore(char *body, int arg) { (void)body; (void)arg; }

/* ---- the channel being played: a request held open; closing it ends the picture ---- */
static int stream_id, stream_fd = -1, stream_on;
static volatile long long stream_bytes_at;
struct play { int id; char path[256]; };

static void *play_thread(void *v)
{
    struct play *p = v;
    char buf[16384], *cut = NULL;
    int s = relay_connect(20000), have = 0, mine;
    ssize_t r;
    pthread_mutex_lock(&lock);
    mine = p->id == stream_id;
    if (mine) stream_fd = s;
    pthread_mutex_unlock(&lock);
    if (s < 0 || !mine) {
        if (mine) post(EV_NO_RELAY, p->id, NULL, 0, NULL);
        else if (s >= 0) close(s);
        free(p);
        return NULL;
    }
    if (relay_ask(s, p->path) == 0)
        while (have < (int)sizeof(buf) - 1 && (r = read(s, buf + have, sizeof(buf) - 1 - have)) > 0) {
            have += r; buf[have] = 0;
            if ((cut = strstr(buf, "\r\n\r\n"))) break;
        }
    if (!cut) post(EV_NO_RELAY, p->id, NULL, 0, NULL);
    else if (strncmp(buf + 8, " 200", 4)) {
        while (have < (int)sizeof(buf) - 1 && (r = read(s, buf + have, sizeof(buf) - 1 - have)) > 0) have += r;
        buf[have] = 0;
        post(EV_REFUSED, p->id, NULL, 0, strdup(cut + 4));
    } else {
        struct timeval tv = { 0, 0 };                    /* quiet streams are noticed by tick(), not here */
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        post(EV_STARTED, p->id, NULL, 0, NULL);
        while ((r = read(s, buf, sizeof(buf))) > 0)
            if (p->id == stream_id) stream_bytes_at = now_ms();
        post(EV_ENDED, p->id, NULL, 0, NULL);
    }
    pthread_mutex_lock(&lock);
    if (p->id == stream_id) stream_fd = -1;
    close(s);
    pthread_mutex_unlock(&lock);
    free(p);
    return NULL;
}
static void stream_stop(void)
{
    pthread_mutex_lock(&lock);
    stream_id++;
    if (stream_fd >= 0) shutdown(stream_fd, SHUT_RDWR);  /* its thread then closes it */
    stream_fd = -1;
    pthread_mutex_unlock(&lock);
    stream_on = 0;
}

/* ---- channels, and what is remembered between visits ---- */
struct programme { char title[160], sub[160], text[700]; long long start; long length; };
struct channel {
    char num[12], name[64], video[12];
    int hd, radio, fails, no_hw;
    struct programme now, next;
    long long nn_until, nn_tried;
    struct json *guide;                                 /* its programmes in the guide service's answer */
    int logo;                                           /* in logos[], -1 for none */
};
static struct channel *chans;
static int nchans, cur = -1, on_screen = -1, before = -1;

struct pref { char num[12]; int fav, shape, auto43, audio; };    /* shape: 0 as the programme says, 43, 169 */
static struct pref *prefs;
static int nprefs;
static struct { char last[12]; int mode, effect, subs, favstep, filter, guide; } set;
static const char *MODES[] = { "Direct, decoded in hardware", "TV's media player" };
static const char *EFFECTS[] = { "Off", "Standard", "Animation (Anime4K)" };

static struct pref *pref_find(const char *num)
{
    int i;
    for (i = 0; i < nprefs; i++) if (!strcmp(prefs[i].num, num)) return &prefs[i];
    return NULL;
}
static struct pref *pref_of(const char *num)            /* made if there is none */
{
    static struct pref spare;
    struct pref *p = pref_find(num), *more;
    if (p) return p;
    if (!(more = realloc(prefs, (nprefs + 1) * sizeof(*prefs)))) return &spare;
    prefs = more;
    p = &prefs[nprefs++];
    memset(p, 0, sizeof(*p));
    snprintf(p->num, sizeof(p->num), "%s", num);
    return p;
}
static int is_fav(struct channel *c) { struct pref *p = pref_find(c->num); return p && p->fav; }
static int audio_of(struct channel *c) { struct pref *p = pref_find(c->num); return p ? p->audio : 0; }
static int is_43(struct channel *c)
{
    struct pref *p = pref_find(c->num);
    return p && !c->hd && !c->radio && (p->shape ? p->shape == 43 : p->auto43);
}

static void settings_save(void)
{
    char path[340], tmp[348];
    FILE *f;
    int i, bad;
    snprintf(path, sizeof(path), "%s/settings.txt", data_dir);
    snprintf(tmp, sizeof(tmp), "%s.new", path);
    if (!(f = fopen(tmp, "w"))) { note("cannot save the settings: %s", strerror(errno)); return; }
    fprintf(f, "last %s\nmode %d\neffect %d\nsubs %d\nfavstep %d\nfilter %d\nguide %d\n", set.last[0] ? set.last : "-", set.mode, set.effect, set.subs, set.favstep, set.filter, set.guide);
    for (i = 0; i < nprefs; i++)
        if (prefs[i].fav || prefs[i].shape || prefs[i].auto43 || prefs[i].audio)
            fprintf(f, "channel %s %d %d %d %d\n", prefs[i].num, prefs[i].fav, prefs[i].shape, prefs[i].auto43, prefs[i].audio);
    bad = ferror(f);
    if (fclose(f) || bad || rename(tmp, path)) note("cannot save the settings: %s", strerror(errno));
}
static int within(int v, int n) { return v < 0 || v >= n ? 0 : v; }
static void settings_load(void)
{
    char path[340], line[200], num[12];
    FILE *f;
    set.guide = 1;
    snprintf(path, sizeof(path), "%s/settings.txt", data_dir);
    if (!(f = fopen(path, "r"))) return;
    while (fgets(line, sizeof(line), f)) {
        struct pref p = { 0 };
        sscanf(line, "last %11s", set.last); sscanf(line, "mode %d", &set.mode); sscanf(line, "effect %d", &set.effect);
        sscanf(line, "subs %d", &set.subs); sscanf(line, "favstep %d", &set.favstep); sscanf(line, "filter %d", &set.filter); sscanf(line, "guide %d", &set.guide);
        if (sscanf(line, "channel %11s %d %d %d %d", num, &p.fav, &p.shape, &p.auto43, &p.audio) == 5) {
            struct pref *q = pref_of(num);
            memcpy(p.num, q->num, sizeof(p.num));
            p.audio = within(p.audio, 8);
            *q = p;
        }
    }
    fclose(f);
    set.mode = within(set.mode, 2); set.effect = within(set.effect, 3); set.filter = within(set.filter, 5);
}

/* ---- what is on screen ---- */
static struct { int up; char num[16], name[80], sub[400], rx[48]; uint32_t rx_colour; long long until; } banner;
static char msg_text[300] = "Starting Live TV HDHR\xe2\x80\xa6";
static int help_open, list_open, guide_open, set_open;
static int list_sel, *list_items, nlist, set_sel, guide_sel, guide_chan = -1, guide_busy;
static struct programme *guide_rows;
static int nguide;
static const char *guide_from = "";
static char digits[8];
static char box_text[160];
struct track { int kind; char lang[8]; };
static struct track tracks[8];
static int ntracks;
struct subline { int row, col, tall, colour; char text[128]; };
static struct subline subs[24];
static int nsubs, subs_seq = -1, subs_busy;
static long long subs_at;

/* timers: the time each is due, 0 for none */
static long long t_play, t_digits, t_nownext, t_shape, t_begin, t_status, t_subs, t_media, t_watch, t_guide, media_began;
static int media_on, played, refused_now, relay_misses, list_filling;

static void msg(const char *s) { if (strcmp(msg_text, s)) { snprintf(msg_text, sizeof(msg_text), "%s", s); dirty = 1; } }
static void show_banner(const char *num, const char *name, const char *sub, int ms)
{
    snprintf(banner.num, sizeof(banner.num), "%s", num);
    snprintf(banner.name, sizeof(banner.name), "%s", name);
    snprintf(banner.sub, sizeof(banner.sub), "%s", sub);
    banner.rx[0] = 0; banner.up = 1; banner.until = now_ms() + (ms ? ms : 4000);
    dirty = 1;
}
static const char *describe(struct channel *c)
{
    static char t[40];
    if (c->radio) return "Radio";
    snprintf(t, sizeof(t), "%s  %s", c->hd ? "HD" : "SD", !strcmp(c->video, "MPEG2") ? "MPEG-2" : !strcmp(c->video, "H264") ? "H.264" : c->video);
    return t;
}
static const char *clock_text(long long at)
{
    static char ring[4][16];
    static int k;
    time_t t = (time_t)at;
    struct tm m;
    k = (k + 1) % 4;
    if (!at || !localtime_r(&t, &m)) return "";
    snprintf(ring[k], sizeof(ring[k]), "%d:%02d %s", (m.tm_hour + 11) % 12 + 1, m.tm_min, m.tm_hour < 12 ? "am" : "pm");
    return ring[k];
}
static int nn_fresh(struct channel *c) { return c->nn_until > now_ms() && (c->now.title[0] || c->next.title[0]); }
static const char *nn_line(struct channel *c)
{
    static char t[420];
    t[0] = 0;
    if (c->now.title[0]) {
        snprintf(t, sizeof(t), "Now: %s", c->now.title);
        if (c->now.start && c->now.length) snprintf(t + strlen(t), sizeof(t) - strlen(t), "  (until %s)", clock_text(c->now.start + c->now.length));
    }
    if (c->next.title[0]) snprintf(t + strlen(t), sizeof(t) - strlen(t), "%sNext: %s", t[0] ? "      " : "", c->next.title);
    return t[0] ? t : describe(c);
}
static struct channel *chan(void) { return cur >= 0 && cur < nchans ? &chans[cur] : NULL; }

/* ---- playing ---- */
static void media_stop(void)
{
    if (media_on) ask(ignore, 0, 3000, "/mp/stop");
    media_on = 0; t_media = 0;
}
static void stop_playing(int keep_media)
{
    stream_stop();
    if (!keep_media) media_stop();
    nsubs = 0; subs_seq = -1; t_shape = 0; dirty = 1;
}
static void media_started(char *body, int id) { if (!body && id == cur && media_on) msg("The TV's media player could not be started."); }
static void play_now(void)
{
    struct channel *c = chan();
    struct play *p;
    int media;
    t_play = 0;
    if (!c) return;
    if (on_screen != cur) { before = on_screen; on_screen = cur; ntracks = 0; }
    media = c->radio || set.mode == 1;
    stop_playing(media);
    if (!refused_now) msg("");
    if (strcmp(set.last, c->num)) { snprintf(set.last, sizeof(set.last), "%s", c->num); settings_save(); }
    if (media) {
        media_on = 1; media_began = now_ms(); t_media = media_began + 2500;
        ask(media_started, cur, 5000, "/mp/play?ch=%s&cat=none", c->num);
        return;
    }
    if (!(p = calloc(1, sizeof(*p)))) return;
    p->id = stream_id;
    snprintf(p->path, sizeof(p->path), "/sd/%s?size=1080&direct=1%s%s%s", c->num,
             c->no_hw || (strcmp(c->video, "H264") && strcmp(c->video, "MPEG2")) ? "" : !strcmp(c->video, "MPEG2") ? "&hw=1&codec=mpeg2" : "&hw=1",
             c->hd || !set.effect ? "" : set.effect == 2 ? "&a4k=1" : "&enh=1&nr=1&sharp=1&matrix=0&edge=0",
             is_43(c) ? "&shape=43" : "");
    if (audio_of(c)) snprintf(p->path + strlen(p->path), sizeof(p->path) - strlen(p->path), "&audio=%d", audio_of(c));
    note("play %s", p->path);
    stream_on = 1; stream_bytes_at = media_began = now_ms();
    t_shape = now_ms() + 5000;
    thread_start(play_thread, p);
}
static void play_in(int ms) { t_play = now_ms() + ms; }
static void tune(int i, int quick)
{
    struct channel *c;
    if (!nchans) return;
    cur = (i % nchans + nchans) % nchans;
    c = chan();
    c->fails = 0; played = 0; refused_now = 0;
    show_banner(c->num, c->name, nn_fresh(c) ? nn_line(c) : describe(c), 0);
    play_in(quick ? 1 : 450);
    t_nownext = now_ms() + 2000;                        /* only once the channel has been stayed on */
}
static int find_channel(const char *num)
{
    int i;
    for (i = 0; i < nchans; i++) if (!strcmp(chans[i].num, num)) return i;
    return -1;
}
static void step(int d)
{
    int i = cur, n, any = 0;
    if (!nchans) return;
    if (set.favstep)
        for (n = 0; n < nchans; n++) {
            i = (i + d + nchans) % nchans;
            if (is_fav(&chans[i])) { any = 1; break; }
        }
    tune(any ? i : cur + d, 0);
}
static int has(const char *text, const char *what) { return strcasestr(text, what) != NULL; }
static void refused(const char *why)
{
    struct channel *c = chan();
    char t[300];
    if (!c) return;
    if (has(why, "in use")) snprintf(t, sizeof(t), "All of the HDHomeRun's tuners are busy. Stop another viewer or recording, then try again.");
    else if (has(why, "unknown channel")) snprintf(t, sizeof(t), "The HDHomeRun no longer has channel %s  %s. It may need a channel rescan.", c->num, c->name);
    else if (has(why, "no answer")) snprintf(t, sizeof(t), "The HDHomeRun is not answering. Is it switched on and connected?");
    else if (has(why, "nothing is being broadcast")) snprintf(t, sizeof(t), "Channel %s  %s is not broadcasting at the moment.", c->num, c->name);
    else snprintf(t, sizeof(t), "No signal on channel %s  %s", c->num, c->name);
    note("refused: %s", why);
    refused_now = 1;
    msg(t);
    play_in(15000);                                     /* keep looking, slowly, in case it comes back */
}
static void ended(void)
{
    struct channel *c = chan();
    long long lasted = now_ms() - media_began;
    if (!c) return;
    c->fails = lasted > 8000 ? 1 : c->fails + 1;
    note("the stream ended after %lld ms (%d)", lasted, c->fails);
    /* hardware decoding that keeps ending at once: let the processor decode this channel */
    if (lasted < 8000 && c->fails >= 4) c->no_hw = 1;
    /* a remembered sound track the channel no longer sends would end every try: back to the first */
    if (lasted < 8000 && c->fails >= 2 && audio_of(c)) { pref_of(c->num)->audio = 0; settings_save(); c->fails = 0; }
    msg(c->fails > 1 ? "Lost the picture on this channel. Trying again..." : "");
    play_in(c->fails > 5 ? 10000 : c->fails > 1 ? 3000 : 1200);
}
static void media_state(char *body, int id)
{
    struct json *j = json_read(body);
    const char *s = json_str(j, "state");
    if (media_on && id == cur && j) {
        if (!strcmp(s, "playing")) { if (!played) { played = 1; msg(""); } }
        else if (!strcmp(s, "error")) { char t[200]; snprintf(t, sizeof(t), "No picture on this channel (%.60s)", json_str(j, "error")); msg(t); }
        else if (!played && now_ms() - media_began > 15000) msg("Waiting for the picture...");
    }
    json_free(j);
}
/* a few seconds in, the relay knows the shape the programme states for itself */
static void shape_answer(char *body, int id)
{
    struct json *j = json_read(body);
    struct channel *c = chan();
    struct pref *p;
    int says = (int)json_num(j, "shape", 0) == 43;
    if (c && id == cur && json_get(j, "shape") && !c->hd && !c->radio && stream_on) {
        p = pref_of(c->num);
        if (p->auto43 != says) {
            p->auto43 = says;
            settings_save();
            if (!p->shape) play_in(300);
        }
    }
    json_free(j);
}

/* ---- now and next, the guide ---- */
static void programme_from(struct json *j, struct programme *p)
{
    memset(p, 0, sizeof(*p));
    snprintf(p->title, sizeof(p->title), "%s", json_str(j, "title"));
    snprintf(p->text, sizeof(p->text), "%s", json_str(j, "text"));
    p->start = (long long)json_num(j, "start", 0);
    p->length = (long)json_num(j, "duration", 0);
}
static void nn_keep(struct channel *c, char *body)
{
    struct json *j = json_read(body);
    long long left;
    c->nn_tried = now_ms();
    c->nn_until = now_ms() + 60000;
    if (j) { programme_from(json_get(j, "now"), &c->now); programme_from(json_get(j, "next"), &c->next); }
    left = c->now.start + c->now.length - (long long)time(NULL);
    if (c->now.start && left > 30) c->nn_until = now_ms() + left * 1000;
    json_free(j);
    dirty = 1;
}
static void nn_answer(char *body, int i)
{
    if (i < 0 || i >= nchans) return;
    nn_keep(&chans[i], body);
    if (i == cur && nn_fresh(&chans[i]) && !list_open && !set_open && !help_open && !digits[0] && !refused_now)
        show_banner(chans[i].num, chans[i].name, nn_line(&chans[i]), 6000);
}
static void nn_quiet(char *body, int i) { if (i >= 0 && i < nchans) nn_keep(&chans[i], body); }

/* ---- Silicondust's guide service, and channel logos ----
 * The service gives titles, episodes and descriptions for about half a day, for the channels it knows, and
 * the address of a logo for most. It is asked with the key the HDHomeRun hands out for the purpose. It is the
 * only thing asked of the internet, and can be switched off. Whatever goes wrong with it is never an error,
 * only a reason to use the broadcast's own guide, and it is then left alone for ten minutes.
 * Logos are kept in the data folder. A place is made for them only once one has been read, so without them
 * nothing looks amiss. */
#define GUIDE_API "https://api.hdhomerun.com/api/guide?Duration=12&DeviceAuth="
#define GUIDE_KEEP 1800
struct logo { char url[200]; uint32_t *px; int asked, wanted; long long tried; };
static struct logo *logos;
static int nlogos, logos_good, logos_busy;
static struct json *guide_tree;
static int guide_loading, guide_owner, list_asked, guide_waits;
static long long guide_at, guide_failed;               /* time() of the answer; now_ms() of the failure */

/* runs hdhr-fetch over a list of "<address> <file>" lines; told[i] is set for each that came */
static int fetch(const char *lines, int n, char *told)
{
    char prog[340], ca[340], line[32];
    int in[2], out[2], i = 0;
    size_t len = strlen(lines);
    pid_t p;
    FILE *f;
    if (getenv("HDHR_FETCH")) snprintf(prog, sizeof(prog), "%s", getenv("HDHR_FETCH")); else snprintf(prog, sizeof(prog), "%s/bin/hdhr-fetch", app_dir);
    snprintf(ca, sizeof(ca), "%s/cacert.pem", app_dir);
    memset(told, 0, n);
    if (pipe2(in, O_CLOEXEC)) return -1;
    if (pipe2(out, O_CLOEXEC)) { close(in[0]); close(in[1]); return -1; }
    p = fork();
    if (p == 0) {
        dup2(in[0], 0); dup2(out[1], 1);
        signal(SIGTERM, SIG_DFL); signal(SIGINT, SIG_DFL); signal(SIGPIPE, SIG_DFL);
        execl(prog, "hdhr-fetch", ca, (char *)NULL);
        _exit(127);
    }
    close(in[0]); close(out[1]);
    if (p > 0 && len < 60000 && write(in[1], lines, len) < 0) { /* it did not start: seen below */ }
    close(in[1]);
    if (p > 0 && (f = fdopen(out[0], "r"))) {
        while (i < n && fgets(line, sizeof(line), f)) told[i++] = line[0] == '1';
        fclose(f);
    } else close(out[0]);
    if (p > 0) waitpid(p, NULL, 0);
    return p > 0 ? 0 : -1;
}
static char *file_read(const char *path)
{
    FILE *f = fopen(path, "rb");
    char *b = NULL;
    long n;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); n = ftell(f); rewind(f);
    if (n > 0 && n < 9000000 && (b = malloc(n + 1))) { if (fread(b, 1, n, f) == (size_t)n) b[n] = 0; else { free(b); b = NULL; } }
    fclose(f);
    return b;
}
static int url_safe(const char *u)
{
    const char *p;
    if (strncmp(u, "https://", 8) || strlen(u) >= sizeof(logos[0].url)) return 0;
    for (p = u + 8; *p; p++) if (!strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._~/-%", *p)) return 0;
    return 1;
}
struct guide_news { struct json *tree; long long at; };
static void guide_arrived(char *body, int owner);
static void *guide_thread(void *v)
{
    int owner = (int)(intptr_t)v, i;
    char path[340], told[1], *body;
    struct guide_news *news = calloc(1, sizeof(*news));
    struct json *j, *c;
    struct stat st;
    long long t = time(NULL);
    snprintf(path, sizeof(path), "%s/guide.json", data_dir);
    if (stat(path, &st) || st.st_mtime > t || t - st.st_mtime > GUIDE_KEEP) {
        char lines[1200], key[600] = "";
        const char *a;
        unlink(path);
        j = json_read(body = relay_get("/discover.json", 4000));
        for (a = json_str(j, "DeviceAuth"), i = 0; *a && i < 590; a++)
            i += snprintf(key + i, sizeof(key) - i, isalnum((unsigned char)*a) || strchr("-_.~", *a) ? "%c" : "%%%02X", (unsigned char)*a);
        json_free(j); free(body);
        if (key[0]) { snprintf(lines, sizeof(lines), GUIDE_API "%s %s\n", key, path); fetch(lines, 1, told); }
    }
    if (news && !stat(path, &st) && (body = file_read(path))) {
        int any = 0;
        j = json_read(body);
        free(body);
        if (j && j->type == '[') for (c = j->kid; c && !any; c = c->next) any = json_first(json_get(c, "Guide")) != NULL;
        if (any) { news->tree = j; news->at = st.st_mtime; } else { json_free(j); unlink(path); }
    }
    post(EV_ANSWER, 0, guide_arrived, owner, (char *)news);
    return NULL;
}
static int guide_fresh(void) { return guide_tree && time(NULL) - guide_at < GUIDE_KEEP && time(NULL) >= guide_at; }
/* 1: the answer is on its way, and guide_done() is called when it is known */
static int guide_load(void)
{
    if (guide_loading) return 1;
    if (!set.guide || guide_fresh() || (guide_failed && now_ms() - guide_failed < 600000)) return 0;
    guide_loading = 1;
    thread_start(guide_thread, (void *)(intptr_t)guide_owner);
    return 1;
}
static const char *number_of(struct json *c, char *room)   /* sent as text or as a number */
{
    struct json *n = json_get(c, "GuideNumber");
    room[0] = 0;
    if (n && n->type == 's') snprintf(room, 16, "%s", n->str); else if (n && n->type == 'n') snprintf(room, 16, "%g", n->num);
    return room;
}
static int logo_at(const char *url)
{
    struct logo *more;
    int i;
    for (i = 0; i < nlogos; i++) if (!strcmp(logos[i].url, url)) return i;
    if (!url_safe(url) || !(more = realloc(logos, (nlogos + 1) * sizeof(*logos)))) return -1;
    logos = more;
    memset(&logos[nlogos], 0, sizeof(*logos));
    snprintf(logos[nlogos].url, sizeof(logos[0].url), "%s", url);
    return nlogos++;
}
static void logos_path(char *t, size_t n) { snprintf(t, n, "%s/logos.txt", data_dir); }
/* each channel's logo, as remembered from the service's last answer */
static void logos_match(void)
{
    char path[340], line[260], num[12], url[200];
    FILE *f;
    int i;
    logos_path(path, sizeof(path));
    for (i = 0; i < nchans; i++) chans[i].logo = -1;
    if (!(f = fopen(path, "r"))) return;
    while (fgets(line, sizeof(line), f))
        if (sscanf(line, "%11s %199s", num, url) == 2) for (i = 0; i < nchans; i++) if (!strcmp(chans[i].num, num)) chans[i].logo = logo_at(url);
    fclose(f);
}
static void guide_match(void)
{
    struct json *c;
    char num[16];
    int i;
    for (i = 0; i < nchans; i++) chans[i].guide = NULL;
    for (c = json_first(guide_tree); c; c = c->next) {
        number_of(c, num);
        for (i = 0; i < nchans; i++) if (!strcmp(chans[i].num, num)) chans[i].guide = json_get(c, "Guide");
    }
}
static void guide_drop(void)
{
    json_free(guide_tree);
    guide_tree = NULL; guide_at = guide_failed = 0;
    guide_match();
}
static void guide_next(int i);
static void guide_arrived(char *body, int owner)
{
    struct guide_news *news = (struct guide_news *)body;
    struct json *c;
    char path[340], tmp[348], num[16];
    FILE *f;
    int n = 0;
    guide_loading = 0;
    if (news && news->tree && owner == guide_owner && set.guide) {
        guide_drop();
        guide_tree = news->tree; guide_at = news->at;
        logos_path(path, sizeof(path));
        snprintf(tmp, sizeof(tmp), "%s.new", path);
        if ((f = fopen(tmp, "w"))) {
            for (c = json_first(guide_tree); c; c = c->next)
                if (url_safe(json_str(c, "ImageURL")) && number_of(c, num)[0] && !strchr(num, ' ')) { fprintf(f, "%s %s\n", num, json_str(c, "ImageURL")); n++; }
            if (fclose(f) || !n || rename(tmp, path)) unlink(tmp);      /* an answer without any: what is remembered is kept */
        }
        guide_match(); logos_match();
        note("the guide service answered; %d logo addresses", n);
    } else {
        if (news) json_free(news->tree);
        guide_failed = now_ms();
        note("nothing from the guide service: using the broadcast's own guide");
    }
    list_asked = 1; dirty = 1;
    if (guide_waits) { guide_waits = 0; if (guide_open) guide_next(guide_chan); }
}

struct logo_job { int n, which[16]; char url[16][200]; };
static void logo_arrived(char *body, int i)
{
    if (i < 0 || i >= nlogos || !body || logos[i].px || !(logos[i].px = malloc(LOGO_PIXELS * 4))) return;
    memcpy(logos[i].px, body, LOGO_PIXELS * 4);
    logos_good++; dirty = 1;
}
static void logos_done(char *body, int n) { (void)body; (void)n; logos_busy = 0; }
static void logo_file(char *t, size_t n, const char *url)
{
    uint64_t h = 1469598103934665603ull;
    while (*url) h = (h ^ (unsigned char)*url++) * 1099511628211ull;
    snprintf(t, n, "%s/logos/%016llx.png", data_dir, (unsigned long long)h);
}
static void *logo_thread(void *v)
{
    struct logo_job *q = v;
    char path[360], lines[16 * 570] = "", told[16];
    int i, n = 0, ask_for[16];
    uint32_t *px;
    snprintf(path, sizeof(path), "%s/logos", data_dir);
    mkdir(path, 0755);
    for (i = 0; i < q->n; i++) {
        logo_file(path, sizeof(path), q->url[i]);
        if ((px = logo_read(path))) post(EV_ANSWER, 0, logo_arrived, q->which[i], (char *)px);
        else { snprintf(lines + strlen(lines), sizeof(lines) - strlen(lines), "%s %s\n", q->url[i], path); ask_for[n++] = i; }
    }
    if (n) {
        fetch(lines, n, told);
        for (i = 0; i < n; i++) if (told[i]) {
            logo_file(path, sizeof(path), q->url[ask_for[i]]);
            if ((px = logo_read(path))) post(EV_ANSWER, 0, logo_arrived, q->which[ask_for[i]], (char *)px); else unlink(path);
        }
    }
    post(EV_ANSWER, 0, logos_done, 0, NULL);
    free(q);
    return NULL;
}
/* the channel's logo if it is there to draw; if not it is noted as wanted, and logos_get() brings it */
static const uint32_t *logo_of(struct channel *c)
{
    if (!set.guide || c->logo < 0 || c->logo >= nlogos) return NULL;
    if (!logos[c->logo].px) logos[c->logo].wanted = 1;
    return logos[c->logo].px;
}
static int logo_room(void) { return set.guide && logos_good > 0; }
static void logos_get(void)
{
    struct logo_job *q;
    int i;
    if (logos_busy || !(q = calloc(1, sizeof(*q)))) return;
    for (i = 0; i < nlogos && q->n < 16; i++) {
        struct logo *l = &logos[i];
        if (!l->wanted) continue;
        l->wanted = 0;
        if (l->px || (l->asked && now_ms() - l->tried < 600000)) continue;
        l->asked = 1; l->tried = now_ms();
        q->which[q->n] = i;
        memcpy(q->url[q->n++], l->url, sizeof(l->url));
    }
    if (!q->n) { free(q); return; }
    logos_busy = 1;
    thread_start(logo_thread, q);
}
static int guide_entry(struct json *e, struct programme *p)
{
    double a = json_num(e, "StartTime", 0), b = json_num(e, "EndTime", 0);
    const char *n = json_str(e, "EpisodeNumber"), *t = json_str(e, "EpisodeTitle");
    memset(p, 0, sizeof(*p));
    if (a < 1 || b <= a || b > 1e11) return 0;
    p->start = (long long)a; p->length = (long)(b - a);
    snprintf(p->title, sizeof(p->title), "%s", json_str(e, "Title")[0] ? json_str(e, "Title") : "No title");
    snprintf(p->sub, sizeof(p->sub), "%s%s%s", n, n[0] && t[0] ? "  " : "", t);
    snprintf(p->text, sizeof(p->text), "%s", json_str(e, "Synopsis"));
    return 1;
}
/* what is on now, for the list: from the service, else from the broadcast */
static const char *now_of(struct channel *c)
{
    struct json *e;
    double t = (double)time(NULL);
    if (set.guide) for (e = json_first(c->guide); e; e = e->next)
        if (json_num(e, "StartTime", 0) <= t && json_num(e, "EndTime", 0) > t && json_str(e, "Title")[0]) return json_str(e, "Title");
    return nn_fresh(c) ? c->now.title : "";
}

#define LIST_ROWS 11
#define GUIDE_ROWS 7
static int top_row(int sel, int rows, int n)
{
    int t = sel - rows / 2;
    if (t > n - rows) t = n - rows;
    return t < 0 ? 0 : t;
}
/* Rows on screen whose programme is not known are asked about one at a time: for a frequency other than the
 * one being watched the relay has to borrow a tuner for a moment. */
static void list_fill(void);
static void list_answer(char *body, int i) { list_filling = 0; nn_quiet(body, i); list_fill(); }
static void list_fill(void)
{
    int k, top = top_row(list_sel, LIST_ROWS, nlist);
    if (!list_open || guide_open || list_filling || !list_asked) return;
    for (k = top; k < nlist && k < top + LIST_ROWS; k++) {
        struct channel *c = &chans[list_items[k]];
        if (now_of(c)[0] || (c->nn_tried && now_ms() - c->nn_tried < 120000)) continue;
        list_filling = 1;
        ask(list_answer, list_items[k], 10000, "/nownext/%s", c->num);
        return;
    }
}
static int guide_add(struct programme *p)
{
    struct programme *more;
    if (!p->title[0] || (p->start && p->start + p->length <= (long long)time(NULL))) return 0;
    if (nguide >= 200 || !(more = realloc(guide_rows, (nguide + 1) * sizeof(*more)))) return 0;
    guide_rows = more;
    guide_rows[nguide++] = *p;
    return 1;
}
static void guide_nn(char *body, int i)
{
    if (i >= 0 && i < nchans && body) nn_keep(&chans[i], body);
    if (!guide_open || i != guide_chan) return;
    guide_busy = 0; dirty = 1;
    guide_add(&chans[i].now); guide_add(&chans[i].next);
    guide_from = nguide ? "From the broadcast (now and next only)" : "";
}
static int by_start(const void *a, const void *b)
{
    long long x = ((const struct programme *)a)->start, y = ((const struct programme *)b)->start;
    return x < y ? -1 : x > y;
}
static void guide_answer(char *body, int i)
{
    struct json *j = json_read(body), *e;
    struct programme p;
    if (guide_open && i == guide_chan) {
        for (e = json_first(json_get(j, "events")); e; e = e->next) { programme_from(e, &p); if (p.start && p.length) guide_add(&p); }
        if (nguide) { qsort(guide_rows, nguide, sizeof(p), by_start); guide_busy = 0; guide_from = "From the broadcast"; }
        else ask(guide_nn, i, 10000, "/nownext/%s", chans[i].num);
        dirty = 1;
    }
    json_free(j);
}
static void guide_start(int i)
{
    guide_chan = i; nguide = 0; guide_sel = 0; guide_open = 1; guide_busy = 1; guide_from = "";
    if (guide_load()) guide_waits = 1; else guide_next(i);
}
/* the best source that has anything: the service, the broadcast's schedule, its now and next */
static void guide_next(int i)
{
    struct json *e;
    struct programme p;
    if (set.guide) for (e = json_first(chans[i].guide); e; e = e->next) if (guide_entry(e, &p)) guide_add(&p);
    if (nguide) { qsort(guide_rows, nguide, sizeof(p), by_start); guide_busy = 0; guide_from = "From Silicondust's guide service"; dirty = 1; }
    else ask(guide_answer, i, 12000, "/schedule/%s", chans[i].num);
}

/* ---- the channel list ---- */
static const char *FILTERS[] = { "All", "Favourites", "HD", "SD", "Radio" };
static const char *NONE[] = { "No channels", "No favourites yet: press Green for All, then Yellow on a channel", "No HD channels in the list",
                              "No SD channels in the list", "No radio channels in the list" };
static void list_build(int keep)
{
    int i;
    nlist = 0; list_sel = 0;
    for (i = 0; i < nchans; i++) {
        struct channel *c = &chans[i];
        int in = set.filter == 0 || (set.filter == 1 && is_fav(c)) || (set.filter == 2 && c->hd && !c->radio) || (set.filter == 3 && !c->hd && !c->radio) || (set.filter == 4 && c->radio);
        if (!in) continue;
        if (i == keep) list_sel = nlist;
        list_items[nlist++] = i;
    }
}
static void open_list(void) { set_open = 0; banner.up = 0; list_build(cur); list_open = 1; list_asked = !guide_load(); }

/* ---- settings ---- */
enum { S_MODE, S_EFFECT, S_SHAPE, S_STEP, S_SUBS, S_TRACK, S_GUIDE, S_BOX, S_HELP, SETTINGS };
static const char *SET_NAMES[] = { "Picture mode", "SD picture effect", "Picture shape, this channel", "Channel up / down goes through",
                                   "Subtitles", "Sound track, this channel", "Programme guide from", "HDHomeRun", "Help" };
static struct { char name[40], ip[20]; int tuners; } boxes[8];
static int nboxes, box_at = -1, box_busy;

static void set_value(int row, char *t, size_t n, int *off)
{
    struct channel *c = chan();
    struct pref *p = c ? pref_find(c->num) : NULL;
    int a = c ? audio_of(c) : 0;
    *off = 0;
    switch (row) {
    case S_MODE: snprintf(t, n, "%s", MODES[set.mode]); break;
    case S_EFFECT: *off = set.mode; snprintf(t, n, "%s", set.mode ? "Only in the Direct picture mode" : EFFECTS[set.effect]); break;
    case S_SHAPE:
        *off = set.mode;
        snprintf(t, n, "%s%s", set.mode ? "Set by the TV's media player" : c && is_43(c) ? "4:3 with bars" : "Full screen",
                 set.mode || !p || c->hd || c->radio ? "" : p->shape ? " (your choice)" : p->auto43 ? " (as the programme says)" : "");
        break;
    case S_STEP: snprintf(t, n, "%s", set.favstep ? "Favourites only" : "All channels"); break;
    case S_SUBS: *off = set.mode; snprintf(t, n, "%s", set.mode ? "Only in the Direct picture mode" : set.subs ? "On" : "Off"); break;
    case S_TRACK:
        if (!c || c->radio || set.mode) snprintf(t, n, "The only one");
        else if (!ntracks) snprintf(t, n, "%s", "looking...");
        else {
            if (a >= ntracks) a = ntracks - 1;
            snprintf(t, n, "%d of %d%s%s%s", a + 1, ntracks, tracks[a].lang[0] ? ": " : "", tracks[a].lang,
                     tracks[a].kind == 3 ? " (audio description)" : tracks[a].kind == 2 ? " (for the hearing impaired)" : "");
        }
        break;
    case S_GUIDE: snprintf(t, n, "%s", set.guide ? "Silicondust's service, then the broadcast" : "The broadcast only (nothing asked of the internet)"); break;
    case S_BOX: snprintf(t, n, "%s", box_text[0] ? box_text : "looking..."); break;
    default: snprintf(t, n, "the buttons");
    }
}
static void status_text(char *body, int arg)
{
    char *a, *b;
    (void)arg;
    dirty = 1;
    if (!body) snprintf(box_text, sizeof(box_text), "no answer from the helper program");
    else if (strstr(body, "no HDHomeRun")) snprintf(box_text, sizeof(box_text), "none found on the network");
    else if ((a = strstr(body, "for ")) && (b = strchr(a, ','))) snprintf(box_text, sizeof(box_text), "found at %.*s", (int)(b - a - 4), a + 4);
}
static void tracks_answer(char *body, int i)
{
    struct json *j = json_read(body), *e;
    if (i == cur && j) {
        ntracks = 0;
        for (e = json_first(json_get(j, "tracks")); e && ntracks < 8; e = e->next) {
            tracks[ntracks].kind = (int)json_num(e, "kind", 0);
            snprintf(tracks[ntracks++].lang, sizeof(tracks[0].lang), "%s", json_str(e, "lang"));
        }
        dirty = 1;
    }
    json_free(j);
}
static void open_settings(void)
{
    list_open = 0; banner.up = 0; set_open = 1; set_sel = 0; nboxes = 0;
    ask(status_text, 0, 2000, "/status");
    ask(tracks_answer, cur, 2000, "/tracks");
}
static void box_say(void)
{
    if (nboxes == 1) snprintf(box_text, sizeof(box_text), "%s at %s (the only one found)", boxes[0].name, boxes[0].ip);
    else snprintf(box_text, sizeof(box_text), "%d found. Using %s, %s", nboxes, box_at >= 0 ? boxes[box_at].name : "HDHomeRun", box_at >= 0 ? boxes[box_at].ip : "?");
}
static void boxes_answer(char *body, int arg)
{
    struct json *j = json_read(body), *e;
    (void)arg;
    box_busy = 0; nboxes = 0; box_at = -1; dirty = 1;
    for (e = json_first(json_get(j, "devices")); e && nboxes < 8; e = e->next) {
        struct in_addr probe;
        if (inet_pton(AF_INET, json_str(e, "address"), &probe) != 1) continue;
        snprintf(boxes[nboxes].ip, sizeof(boxes[0].ip), "%s", json_str(e, "address"));
        snprintf(boxes[nboxes].name, sizeof(boxes[0].name), "%s", json_str(e, "name")[0] ? json_str(e, "name") : "HDHomeRun");
        if (!strcmp(boxes[nboxes].ip, json_str(j, "current"))) box_at = nboxes;
        nboxes++;
    }
    if (nboxes) box_say(); else snprintf(box_text, sizeof(box_text), "none found on the network");
    json_free(j);
}
static void box_changed(char *body, int i)
{
    box_busy = 0; dirty = 1;
    if (!body) { snprintf(box_text, sizeof(box_text), "could not change HDHomeRun"); return; }
    box_at = i; box_say();
    stop_playing(0);
    list_open = guide_open = 0;
    guide_owner++; guide_waits = 0;                     /* and its own guide */
    { char path[340]; snprintf(path, sizeof(path), "%s/guide.json", data_dir); unlink(path); }
    nchans = 0; guide_drop(); cur = on_screen = before = -1; t_play = t_nownext = 0;
    t_begin = now_ms();                                 /* its own channel list, from the top */
}
static void toggle_effect(void)
{
    struct channel *c = chan();
    char t[80];
    if (set.mode) { show_banner("", "SD picture effect", "It works in the Direct picture mode only.", 5000); return; }
    set.effect = (set.effect + 1) % 3;
    settings_save();
    snprintf(t, sizeof(t), "SD picture effect: %s", EFFECTS[set.effect]);
    if (!set_open) show_banner("", t, c && c->hd ? "This is an HD channel: it applies to SD channels" : set.effect == 2 ? "For cartoons and animation on SD channels" :
                               set.effect ? "Clean-up and sharpening for SD channels" : "SD channels as broadcast", 5000);
    if (c && !c->hd && !c->radio) play_in(600);
}
static void toggle_shape(void)
{
    struct channel *c = chan();
    if (!c) return;
    if (c->radio || c->hd || set.mode) {
        if (!set_open) show_banner("", "Picture shape", c->radio ? "Not for radio" : c->hd ? "Only for SD channels: HD is always full screen" : "It works in the Direct picture mode only.", 5000);
        return;
    }
    pref_of(c->num)->shape = is_43(c) ? 169 : 43;       /* flips what is on screen now; from then on the choice is the viewer's */
    settings_save();
    if (!set_open) show_banner(c->num, is_43(c) ? "4:3 with bars" : "Full screen", "Picture shape for this channel (your choice)", 5000);
    play_in(500);
}
static void toggle_subs(void) { set.subs = !set.subs; settings_save(); nsubs = 0; subs_seq = -1; dirty = 1; }
static void change_setting(int d)
{
    struct channel *c = chan();
    switch (set_sel) {
    case S_MODE: set.mode = !set.mode; settings_save(); if (c && !c->radio) { played = 0; c->fails = 0; play_in(700); } break;
    case S_EFFECT: if (!set.mode) toggle_effect(); break;
    case S_SHAPE: toggle_shape(); break;
    case S_STEP: set.favstep = !set.favstep; settings_save(); break;
    case S_SUBS: if (!set.mode) toggle_subs(); break;
    case S_TRACK:
        if (!c || c->radio || set.mode || ntracks < 2) break;
        pref_of(c->num)->audio = (audio_of(c) + d + ntracks) % ntracks;
        settings_save();
        play_in(500);
        break;
    case S_GUIDE: set.guide = !set.guide; settings_save(); guide_drop(); break;
    case S_BOX:
        if (box_busy) break;
        if (!nboxes) { box_busy = 1; snprintf(box_text, sizeof(box_text), "searching the home network..."); ask(boxes_answer, 0, 9000, "/devices.json"); }
        else if (nboxes > 1) { int n = (box_at + 1) % nboxes; box_busy = 1; ask(box_changed, n, 4000, "/device/%s", boxes[n].ip); }
        break;
    default: set_open = 0; help_open = 1;
    }
}

/* ---- the signal, as one word (Blue) ---- */
static double sig_quality = -1, sig_strength;
static void rx_answer(char *body, int i)
{
    struct json *j = json_read(body);
    struct channel *c = chan();
    double lost = -1;
    if (c && i == cur && banner.up) {
        if (!strcmp(json_str(j, "channel"), c->num)) lost = json_num(j, "minute", -1);
        if (sig_quality >= 0 || lost >= 0) {
            int bad = (sig_quality >= 0 && (sig_quality < 60 || sig_strength < 40)) || lost >= 20;
            int some = lost > 0 || (sig_quality >= 0 && sig_quality < 80);
            snprintf(banner.rx, sizeof(banner.rx), "Signal: %s", bad ? "Bad" : some ? "Interference detected" : "Good");
            banner.rx_colour = bad ? 0xffff5a4d : some ? GOLD : GREEN;
            dirty = 1;
        }
    }
    json_free(j);
}
static void tuners_answer(char *body, int i)
{
    struct json *j = json_read(body), *e;
    struct channel *c = chan();
    sig_quality = -1;
    if (c && i == cur) {
        for (e = json_first(j); e; e = e->next)
            if (!strcmp(json_str(e, "VctNumber"), c->num) && json_get(e, "SignalQualityPercent")) {
                double a = json_num(e, "SignalQualityPercent", 0), b = json_num(e, "SymbolQualityPercent", a);
                sig_quality = a < b ? a : b;
                sig_strength = json_num(e, "SignalStrengthPercent", 100);
            }
        ask(rx_answer, i, 2000, "/reception");
    }
    json_free(j);
}
static void show_signal(void)
{
    struct channel *c = chan();
    char t[480];
    if (!c) return;
    snprintf(t, sizeof(t), "%s%s%s", nn_fresh(c) ? nn_line(c) : "", nn_fresh(c) ? "  \xc2\xb7  " : "", describe(c));
    show_banner(c->num, c->name, t, 8000);
    ask(tuners_answer, cur, 3000, "/tuners.json");
}

/* ---- subtitles ---- */
static void subs_answer(char *body, int id)
{
    struct json *j = json_read(body), *e;
    subs_busy = 0;
    if (j && set.subs && stream_on && id == stream_id && (int)json_num(j, "seq", 0) != subs_seq) {
        subs_seq = (int)json_num(j, "seq", 0);
        nsubs = 0;
        for (e = json_first(json_get(json_get(j, "sub"), "lines")); e && nsubs < 24; e = e->next) {
            struct subline *l = &subs[nsubs++];
            l->row = (int)json_num(e, "row", 0); l->col = (int)json_num(e, "col", 0);
            l->tall = (int)json_num(e, "tall", 0); l->colour = (int)json_num(e, "colour", 7);
            snprintf(l->text, sizeof(l->text), "%s", json_str(e, "text"));
        }
        subs_at = now_ms(); dirty = 1;
    } else if (nsubs && now_ms() - subs_at > 12000) { nsubs = 0; dirty = 1; }      /* never left up for ever */
    json_free(j);
}

/* ---- starting up ---- */
static void lineup(char *body, int arg)
{
    struct json *j = json_read(body), *e;
    int n = 0, i;
    (void)arg;
    for (e = json_first(j); e; e = e->next) n++;
    if (n && j->type == '[') {
        free(chans); free(list_items);
        chans = calloc(n, sizeof(*chans)); list_items = calloc(n, sizeof(int));
        nchans = 0;
        if (chans && list_items) for (e = json_first(j); e; e = e->next) {
            struct channel *c = &chans[nchans];
            const char *v = json_str(e, "VideoCodec"), *a = json_str(e, "AudioCodec"), *g = json_str(e, "GuideNumber");
            int video = v[0] && strcmp(v, "None"), audio = a[0] && strcmp(a, "None");
            if (json_num(e, "DRM", 0) || (!video && !audio) || !g[0] || strspn(g, "0123456789.") != strlen(g)) continue;
            snprintf(c->num, sizeof(c->num), "%s", g);
            snprintf(c->name, sizeof(c->name), "%s", json_str(e, "GuideName"));
            snprintf(c->video, sizeof(c->video), "%s", v);
            c->hd = json_num(e, "HD", 0) != 0; c->radio = !video;
            nchans++;
        }
    } else nchans = 0;
    json_free(j);
    note("%d channels", nchans);
    if (!nchans) {
        msg("No HDHomeRun found on the home network, or it gave no channel list. Looking again every few seconds.");
        t_begin = now_ms() + 5000;
        return;
    }
    msg("");
    guide_match(); logos_match();
    t_guide = now_ms() + 6000;
    i = find_channel(set.last);
    tune(i >= 0 ? i : 0, 1);
}

static pid_t relay_pid;
static void relay_start(void)
{
#ifndef NO_RELAY
    char path[340], v[340], number[12];
    pid_t p;
    if (relay_pid > 0 && waitpid(relay_pid, NULL, WNOHANG) == 0) return;       /* still there */
    snprintf(path, sizeof(path), "%s/bin/hdhr-relay", app_dir);
    p = fork();
    if (p == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);               /* it leaves when we are gone, however that happened */
        signal(SIGTERM, SIG_DFL); signal(SIGINT, SIG_DFL); signal(SIGPIPE, SIG_DFL);
        snprintf(v, sizeof(v), "%s/bin/ffmpeg", app_dir); setenv("HDHR_FFMPEG", v, 1);
        snprintf(v, sizeof(v), "%s/bin/tvgpu-helper", app_dir); setenv("HDHR_HELPER", v, 1);
        snprintf(v, sizeof(v), "%s/bin/media-helper.js", app_dir); setenv("HDHR_MEDIA_JS", v, 1);
        snprintf(v, sizeof(v), "%s/hdhomerun.addr", data_dir); setenv("HDHR_BOX_FILE", v, 1);
        snprintf(number, sizeof(number), "%d", port);
        execl(path, "hdhr-relay", "auto", number, "10", (char *)NULL);
        fprintf(stderr, "cannot start %s: %s\n", path, strerror(errno));
        _exit(127);
    }
    relay_pid = p;
    note("relay started, pid %d", (int)p);
#endif
}
static void relay_stop(void)
{
    int i;
    if (relay_pid <= 0) return;
    kill(relay_pid, SIGTERM);                           /* it lets the tuner go and puts the picture settings back */
    for (i = 0; i < 40 && waitpid(relay_pid, NULL, WNOHANG) == 0; i++) usleep(50000);
    if (i == 40) note("the relay is still putting things back; it finishes by itself");
}
static void status_answer(char *body, int arg)
{
    static int began;
    (void)arg;
    if (body) {
        relay_misses = 0;
        if (!began) { began = 1; t_begin = now_ms(); }
        t_status = now_ms() + 3000;
        return;
    }
    relay_misses++;
    t_status = now_ms() + (began ? 1500 : 300);
    if (relay_misses == 25 && !began) msg("Live TV HDHR could not start: its helper program is not answering.");
    /* also when ours could not start because the last visit's had not quite finished */
    if (relay_misses >= 2) relay_start();
}

/* ---- buttons ---- */
static void commit_digits(void)
{
    char n[8];
    int i = find_channel(digits);
    snprintf(n, sizeof(n), "%s", digits);
    digits[0] = 0; t_digits = 0;
    if (i >= 0) tune(i, 1); else show_banner(n, "No such channel", "", 2000);
}
static int guide_key(enum key k)
{
    int i = guide_chan;
    switch (k) {
    case K_UP: if (nguide) guide_sel = (guide_sel - 1 + nguide) % nguide; break;
    case K_DOWN: if (nguide) guide_sel = (guide_sel + 1) % nguide; break;
    case K_CHUP: guide_sel = guide_sel > GUIDE_ROWS - 1 ? guide_sel - (GUIDE_ROWS - 1) : 0; break;
    case K_CHDOWN: guide_sel += GUIDE_ROWS - 1; if (guide_sel >= nguide) guide_sel = nguide ? nguide - 1 : 0; break;
    case K_OK: guide_open = list_open = 0; if (i != cur) tune(i, 1); break;
    case K_BACK: case K_LEFT: guide_open = 0; break;
    default: break;
    }
    return 1;
}
static int list_key(enum key k)
{
    int keep;
    struct channel *c;
    switch (k) {
    case K_UP: if (nlist) list_sel = (list_sel - 1 + nlist) % nlist; break;
    case K_DOWN: if (nlist) list_sel = (list_sel + 1) % nlist; break;
    case K_CHUP: list_sel = list_sel > LIST_ROWS - 1 ? list_sel - (LIST_ROWS - 1) : 0; break;
    case K_CHDOWN: list_sel += LIST_ROWS - 1; if (list_sel >= nlist) list_sel = nlist ? nlist - 1 : 0; break;
    case K_OK:
        if (!nlist) break;
        list_open = 0;
        c = &chans[list_items[list_sel]];
        if (list_items[list_sel] != cur) tune(list_items[list_sel], 1); else show_banner(c->num, c->name, describe(c), 0);
        break;
    case K_YELLOW:
        if (!nlist) break;
        c = &chans[list_items[list_sel]];
        pref_of(c->num)->fav = !is_fav(c);
        settings_save();
        if (set.filter == 1) { keep = list_sel; list_build(-1); list_sel = keep < nlist ? keep : nlist ? nlist - 1 : 0; }
        break;
    case K_GREEN: keep = nlist ? list_items[list_sel] : cur; set.filter = (set.filter + 1) % 5; settings_save(); list_build(keep); break;
    case K_RIGHT: if (nlist) guide_start(list_items[list_sel]); break;
    case K_BACK: case K_LEFT: list_open = 0; break;
    default: if (k >= K_0 && k <= K_9) { list_open = 0; return 0; }     /* a number: straight to that channel */
    }
    return 1;
}
static int set_key(enum key k)
{
    switch (k) {
    case K_UP: set_sel = (set_sel - 1 + SETTINGS) % SETTINGS; break;
    case K_DOWN: set_sel = (set_sel + 1) % SETTINGS; break;
    case K_OK: case K_RIGHT: change_setting(1); break;
    case K_LEFT: case K_BACK: set_open = 0; break;
    default: break;
    }
    return 1;
}
static void press(enum key k)
{
    dirty = 1;
    if (k == K_HOME) { stop_asked = 1; return; }
    if (help_open) { help_open = 0; return; }           /* any button closes it */
    if (guide_open && guide_key(k)) return;
    if (list_open && list_key(k)) return;
    if (set_open && set_key(k)) return;
    if (k >= K_0 && k <= K_9) {
        size_t n = strlen(digits);
        char t[12];
        if (!nchans) return;
        if (n < 4) { digits[n] = (char)('0' + (k - K_0)); digits[n + 1] = 0; }
        snprintf(t, sizeof(t), "%s_", digits);
        show_banner(t, "", "Press OK, or wait", 2500);
        t_digits = now_ms() + 1800;
        return;
    }
    switch (k) {
    case K_CHUP: step(1); break;
    case K_CHDOWN: step(-1); break;
    case K_UP: case K_DOWN:                             /* the list, with the cursor already moved one row that way */
        if (cur < 0) break;
        open_list();
        if (nlist) list_sel = (list_sel + (k == K_DOWN ? 1 : -1) + nlist) % nlist;
        break;
    case K_OK: if (digits[0]) commit_digits(); else if (cur >= 0) open_list(); break;
    case K_RIGHT: open_settings(); break;
    case K_LEFT: if (before >= 0 && before < nchans && before != cur) tune(before, 1); break;
    case K_RED: help_open = 1; banner.up = 0; break;
    case K_GREEN: toggle_effect(); break;
    case K_YELLOW: toggle_shape(); break;
    case K_BLUE: show_signal(); break;
    case K_SUBS: toggle_subs(); show_banner("", set.subs ? "Subtitles ON" : "Subtitles OFF", set.subs ? "Shown when the programme has them" : "", 0); break;
    case K_BACK: stop_asked = 1; break;
    default: break;
    }
}

/* ---- drawing ---- */
static void row_box(int x, int y, int w, int on) { if (on) box(x, y, w, 66, 8, BLUE); }
static void hint(int x, int y, const char *s) { text(F24, x, y, GREY, 0, s); }

static void draw_banner(void)
{
    int nw = banner.num[0] ? text_width(B64, banner.num) + 32 : 0, w, h, x = 80, y, t, i = banner.num[0] ? find_channel(banner.num) : -1, lw;
    const uint32_t *logo = i >= 0 ? logo_of(&chans[i]) : NULL;
    if (nw && nw < 130) nw = 130;
    lw = logo ? LOGO[LOGO_BANNER].w + 22 : 0;
    nw += lw;
    w = nw + text_width(F40, banner.name);
    if ((t = text_width(F28, banner.sub)) > w) w = t;
    if ((t = text_width(F28, banner.rx)) > w) w = t;
    if (w < 520) w = 520;
    if (w > 1690) w = 1690;
    h = 22 + 76 + (banner.sub[0] ? 38 : 0) + (banner.rx[0] ? 38 : 0) + 22;
    y = H - 90 - h;
    box(x, y, w + 68, h, 10, 0xd90c0e14);
    x += 34; y += 22;
    if (logo) logo_draw(logo, LOGO_BANNER, x, y - 8);
    if (nw) text(B64, x + lw, y, WHITE, 0, banner.num);
    text(F40, x + nw, y + fonts[B64].ascent - fonts[F40].ascent, WHITE, w - nw, banner.name);
    y += 78;
    if (banner.sub[0]) { text(F28, x, y, GREY, w, banner.sub); y += 38; }
    if (banner.rx[0]) text(F28, x, y, banner.rx_colour, w, banner.rx);
}
static void draw_list(void)
{
    int lw = logo_room() ? LOGO[LOGO_LIST].w + 14 : 0, x = 60, y = 70, w = 1180 + lw, i, top = top_row(list_sel, LIST_ROWS, nlist), rows = nlist < 1 ? 1 : nlist < LIST_ROWS ? nlist : LIST_ROWS, tx;
    char t[200];
    box(x, y, w, 26 + 66 + rows * 66 + 52 + 20, 12, PANEL);
    x += 30; y += 26; w -= 60;
    text(F40, x, y, WHITE, 0, "Channels");
    for (i = 4, tx = x + w; i >= 0; i--) {
        int f = i == set.filter ? B26 : F24, tw = text_width(f, FILTERS[i]) + 34;
        tx -= tw;
        box(tx, y, tw, 46, 23, i == set.filter ? GREEN : 0xff3a4150);
        if (i != set.filter) box(tx + 2, y + 2, tw - 4, 42, 21, 0xff11141b);
        text(f, tx + 17, y + (46 - fonts[f].line) / 2, i == set.filter ? 0xff10131a : GREY, 0, FILTERS[i]);
        tx -= 10;
    }
    y += 66;
    if (!nlist) text(F32, x + 16, y + 14, WHITE, w - 32, NONE[set.filter]);
    for (i = top; i < nlist && i < top + LIST_ROWS; i++, y += 66) {
        struct channel *c = &chans[list_items[i]];
        const char *d = describe(c), *now = now_of(c);
        const uint32_t *logo = logo_of(c);
        int dw = text_width(F24, d), room = w - 32 - 32 - 44 - 110 - dw - 32 - lw, at, x0 = x;
        row_box(x, y, w, i == list_sel);
        if (list_items[i] == cur) box(x + 16, y + 24, 18, 18, 9, GREEN);
        if (is_fav(c)) text(F32, x + 48, y + 14, GOLD, 0, "\xe2\x98\x85");
        if (logo && lw) logo_draw(logo, LOGO_LIST, x + 86, y + 6);
        x += lw;
        text(F32, x + 92, y + 14, WHITE, 0, c->num);
        at = text(F32, x + 202, y + 14, WHITE, room, c->name);
        if (now[0] && x + 202 + room - at > 90) text(F28, at + 26, y + 17, i == list_sel ? WHITE : GREY, x + 202 + room - at - 26, now);
        x = x0;
        text(F24, x + w - 16 - dw, y + 20, i == list_sel ? WHITE : GREY, 0, d);
    }
    if (!nlist) y += 66;
    snprintf(t, sizeof(t), "OK: watch    Right: later    Yellow: favourite    Green: show %s    Back: close", FILTERS[(set.filter + 1) % 5]);
    hint(x, y + 14, t);
}
static void draw_guide(void)
{
    struct channel *c = &chans[guide_chan];
    const uint32_t *logo = logo_of(c);
    int x = 60, y = 70, w = 1300, i, top = top_row(guide_sel, GUIDE_ROWS, nguide), used;
    long long t = time(NULL);
    char line[200];
    box(x, y, w, 26 + 66 + GUIDE_ROWS * 66 + 230 + 52, 12, PANEL);
    x += 30; y += 26; w -= 60;
    snprintf(line, sizeof(line), "%s   %s", c->num, c->name);
    if (logo) logo_draw(logo, LOGO_HEAD, x, y - 10);
    text(F40, x + (logo ? LOGO[LOGO_HEAD].w + 18 : 0), y, WHITE, w - 110, line);
    y += 66;
    if (!nguide) text(F32, x + 16, y + 14, WHITE, 0, guide_busy ? "Looking for the programmes..." : "No programme information for this channel");
    for (i = top; i < nguide && i < top + GUIDE_ROWS; i++) {
        struct programme *p = &guide_rows[i];
        int ry = y + (i - top) * 66, on = p->start <= t && p->start + p->length > t, ow = on ? text_width(F24, "on now") + 28 : 0;
        row_box(x, ry, w, i == guide_sel);
        text(F32, x + 16, ry + 14, GOLD, 0, clock_text(p->start));
        text(F32, x + 206, ry + 14, WHITE, w - 206 - 16 - ow, p->title);
        if (on) text(F24, x + w - 16 - ow + 28, ry + 20, i == guide_sel ? WHITE : GREY, 0, "on now");
    }
    y += GUIDE_ROWS * 66 + 16;
    if (nguide) {
        struct programme *p = &guide_rows[guide_sel];
        if (p->sub[0]) { text(F28, x, y, GREY, w, p->sub); y += 38; }
        used = text_lines(F28, x, y, w, 38, p->sub[0] ? 3 : 4, 0xffe6e9ee, p->text, 0, 1);
        if (p->length > 0) {
            snprintf(line, sizeof(line), "%s to %s", clock_text(p->start), clock_text(p->start + p->length));
            text(F28, x, y + used * 38, GREY, 0, line);
        }
        if (p->sub[0]) y -= 38;
    }
    snprintf(line, sizeof(line), "%s%sOK: watch this channel    Back: channel list", guide_from, guide_from[0] ? "    " : "");
    hint(x, y + 206, line);
}
static void draw_settings(void)
{
    int x = 210, y = 70, w = 1500, i, off;
    char t[200];
    box(x, y, w, 26 + 66 + SETTINGS * 66 + 52 + 20, 12, PANEL);
    x += 30; y += 26; w -= 60;
    text(F40, x, y, WHITE, 0, "Settings");
    y += 66;
    for (i = 0; i < SETTINGS; i++, y += 66) {
        set_value(i, t, sizeof(t), &off);
        row_box(x, y, w, i == set_sel);
        text(F32, x + 16, y + 14, WHITE, 0, SET_NAMES[i]);
        text(F32, x + 600, y + 14, off ? (i == set_sel ? 0xffc9d3e2 : 0xff8a919c) : GOLD, w - 616, t);
    }
    hint(x, y + 14, "Up / Down: choose    OK or Right: change    Left or Back: close");
}
static void draw_help(void)
{
    static const char *HELP[][2] = {
        { "Channel up / down", "next or previous channel" }, { "Up / Down", "open the channel list" }, { "Numbers", "go to a channel" },
        { "Left", "back to the channel you were on before" },
        { "OK", "channel list (there: Yellow marks a favourite, Green shows All, Favourites, HD, SD or Radio, Right what is on later)" },
        { "Right", "settings (subtitles and the sound track are chosen there)" }, { "Green", "SD picture effect (Direct mode)" },
        { "Yellow", "picture shape (Direct mode)" }, { "Blue", "the signal, and what is on now and next" }, { "Red", "this help" }, { "Back", "leave Live TV HDHR" } };
    int i, n = 0, x = 460, y = 100, count = sizeof(HELP) / sizeof(HELP[0]);
    for (i = 0; i < count; i++) n += text_lines(F32, 0, 0, 640, 46, 4, WHITE, HELP[i][1], 0, 0);
    box(x, y, 1088, 34 + 74 + n * 46 + 60 + 24, 12, PANEL);
    x += 44; y += 34;
    text(F40, x, y, WHITE, 0, "Live TV HDHR");
    y += 70;
    for (i = 0; i < count; i++) {
        text(F32, x, y, GOLD, 0, HELP[i][0]);
        y += 46 * text_lines(F32, x + 350, y, 640, 46, 4, WHITE, HELP[i][1], 0, 1);
    }
    hint(x, y + 16, "Volume and mute are the TV's own. Press any button to close this.");
}
static void draw_subs(void)
{
    static const uint32_t C[] = { 0xff000000, 0xffff3333, 0xff33ff33, 0xffffff33, 0xff5555ff, 0xffff33ff, 0xff33ffff, WHITE };
    int i;
    for (i = 0; i < nsubs; i++) {
        struct subline *l = &subs[i];
        int f = l->tall ? M56 : M34, x = 240 + l->col * 36, y = l->row * 42;
        box(x, y, text_width(f, l->text) + 20, l->tall ? 84 : 44, 0, 0xc7000000);
        text(f, x + 10, y + ((l->tall ? 84 : 44) - fonts[f].line) / 2, C[l->colour & 7], 0, l->text);
    }
}
static void draw_message(void)
{
    int n = text_lines(F40, 0, 0, 1400, 56, 4, WHITE, msg_text, 1, 0), w = text_width(F40, msg_text);
    if (w > 1400) w = 1400;
    box((W - w) / 2 - 40, 420, w + 80, n * 56 + 40, 12, 0xb30c0e14);
    text_lines(F40, (W - 1400) / 2, 440, 1400, 56, 4, WHITE, msg_text, 1, 1);
}
static void render(void)
{
    static struct box last;
    struct box area, here;
    struct channel *c = chan();
    canvas_clear();
    /* no picture behind us: black, so what the TV had on screen before does not show through */
    if ((!stream_on && !media_on) || (c && c->radio)) black();
    if (nsubs && set.subs) draw_subs();
    if (c && c->radio && !list_open && !set_open && !help_open) {
        char t[90];
        snprintf(t, sizeof(t), "%s   %s", c->num, c->name);
        text_middle(F90, 110, 300, 1700, WHITE, t);
        text_middle(F40, 110, 420, 1700, GREY, "Radio");
    }
    if (msg_text[0] && !list_open && !set_open && !help_open) draw_message();
    if (banner.up) draw_banner();
    if (guide_open) draw_guide(); else if (list_open) draw_list();
    if (set_open) draw_settings();
    if (help_open) draw_help();
    here = drawn;
    if (last.x1 > last.x0) mark(last.x0, last.y0, last.x1, last.y1);    /* and where things have gone from */
    area = drawn;
    drawn = last = here;
    screen_show(area);
    dirty = 0;
}

/* ---- the loop ---- */
static int due(long long *t) { if (*t && now_ms() >= *t) { *t = 0; return 1; } return 0; }
static void tick(void)
{
    struct channel *c = chan();
    if (banner.up && now_ms() >= banner.until) { banner.up = 0; dirty = 1; }
    if (due(&t_status)) ask(status_answer, 0, 2000, "/status");
    if (due(&t_begin)) ask(lineup, 0, 8000, "/lineup.json");
    if (due(&t_digits) && digits[0]) commit_digits();
    if (due(&t_guide) && set.guide) {                   /* for the logos: at the first start, then once a week */
        char path[340];
        struct stat st;
        logos_path(path, sizeof(path));
        if (stat(path, &st) || time(NULL) - st.st_mtime > 7 * 86400) guide_load();
    }
    logos_get();
    if (due(&t_play)) play_now();
    if (due(&t_nownext) && c && !nn_fresh(c)) ask(nn_answer, cur, 10000, "/nownext/%s", c->num);
    if (due(&t_shape) && stream_on && c && !c->hd) ask(shape_answer, cur, 2500, "/shape");
    if (due(&t_media) && media_on) { ask(media_state, cur, 2000, "/mp/state"); t_media = now_ms() + 2500; }
    if (due(&t_subs)) {
        t_subs = now_ms() + 300;
        if (set.subs && stream_on && !subs_busy) { subs_busy = 1; ask(subs_answer, stream_id, 1500, "/subs"); }
    }
    if (due(&t_watch)) {
        t_watch = now_ms() + 2000;
        list_fill();
        /* when the programme on screen ends, find out what has started */
        if (c && c->now.title[0] && c->nn_until <= now_ms() && now_ms() - c->nn_tried > 20000) { c->nn_tried = now_ms(); ask(nn_quiet, cur, 10000, "/nownext/%s", c->num); }
        /* a picture whose stream has gone quiet is started again; a channel's start gets longer */
        if (stream_on && now_ms() - stream_bytes_at > (stream_bytes_at == media_began ? 22000 : 10000)) {
            msg("The picture stopped arriving. Starting it again...");
            play_in(1);
        }
    }
}
static void handle_events(void)
{
    struct event *e, *n;
    pthread_mutex_lock(&lock);
    e = queue_first; queue_first = queue_last = NULL;
    pthread_mutex_unlock(&lock);
    for (; e; e = n) {
        n = e->next;
        if (e->kind == EV_ANSWER) e->fn(e->body, e->arg);
        else if (e->id == stream_id && stream_on) {
            if (e->kind == EV_STARTED) { refused_now = 0; msg(""); note("the channel started after %lld ms", now_ms() - media_began); }
            else {
                stream_on = 0; t_shape = 0; nsubs = 0;
                if (e->kind == EV_REFUSED) refused(e->body ? e->body : "");
                else if (e->kind == EV_ENDED) ended();
                else { msg("Lost contact with Live TV HDHR's helper program. Trying again..."); relay_start(); play_in(3000); }
            }
        }
        free(e->body);
        free(e);
    }
}
static void on_signal(int s) { (void)s; stop_asked = 1; }

int main(int argc, char **argv)
{
    char path[340];
    struct sigaction sa;
    enum key k;
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc > 1) snprintf(app_dir, sizeof(app_dir), "%s", argv[1]);
    if (argc > 2) snprintf(data_dir, sizeof(data_dir), "%s", argv[2]);
    snprintf(path, sizeof(path), "%s/letters.bin", app_dir);
    if (font_load(path)) { fprintf(stderr, "cannot read %s\n", path); return 2; }
    if (pipe2(wake_pipe, O_NONBLOCK | O_CLOEXEC)) return 2;
    signal(SIGPIPE, SIG_IGN);
    settings_load();
    if (screen_open()) return 3;
    memset(&sa, 0, sizeof(sa));                         /* after the graphics library has set its own */
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL); sigaction(SIGINT, &sa, NULL); sigaction(SIGHUP, &sa, NULL);
    relay_start();
    t_status = now_ms() + 100; t_subs = t_watch = now_ms() + 1000;
    while (!stop_asked) {
        while (!stop_asked && (k = next_key()) != K_NONE) press(k);
        handle_events();
        tick();
        if (dirty && !stop_asked) render();
        wait_for_something(40);
    }
    note("leaving");
    stream_stop();                                      /* lets the tuner go */
    if (media_on) { ask(ignore, 0, 1000, "/mp/stop"); usleep(300000); }
    canvas_clear();
    screen_close();
    relay_stop();
    note("left");
    return 0;
}

#ifdef HOST
#include "host.h"
#else
#include "tv.h"
#endif
