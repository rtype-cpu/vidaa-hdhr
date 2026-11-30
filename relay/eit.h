/* Now and next: reads the broadcaster's programme information out of a DVB transport stream.
 *
 * Feed it 188-byte transport packets, any packets in any amount; it looks only at the ones it needs
 * (the event information table on packet number 0x12, and the clock on 0x14). Then ask for the present
 * or the following programme of a service by its programme number (the HDHomeRun's lineup calls it
 * ProgramNumber).
 *
 * Where the packets come from matters: an HDHomeRun's ordinary channel address (/auto/v<number>) leaves
 * packet 0x12 out. The whole frequency (/auto/ch<frequency in Hz>) carries it, for every service on that
 * frequency. See docs/now-and-next.md.
 *
 * No memory is allocated and nothing is read or written but the structure given. Not thread safe: one
 * structure, one thread at a time.
 */
#ifndef LIVETV_EIT_H
#define LIVETV_EIT_H

#include <stddef.h>

#define EIT_MAX_SERVICES 64     /* services remembered at once; one frequency carries about ten */
#define EIT_TITLE 192           /* bytes of UTF-8, with the closing zero */
#define EIT_TEXT 512

struct eit_event {
    unsigned event_id;
    long long start;            /* seconds since 1970-01-01 00:00 UTC */
    unsigned duration;          /* seconds */
    int running;                /* the broadcaster's running status: 4 = running, 1 = not running, 0 = not said */
    int rating;                 /* minimum age from the parental rating, 0 = none given */
    int genre;                  /* first content byte (top four bits = kind of programme), -1 = none given */
    char lang[4];
    char title[EIT_TITLE];
    char text[EIT_TEXT];        /* the short description, with any extended description added after it */
};

/* One programme of the schedule: the same facts as above with shorter room for the words, because many
 * are kept. */
#define EIT_SCHED_MAX 640       /* programmes of the schedule remembered at once, over all services */
#define EIT_SCHED_TITLE 96
#define EIT_SCHED_TEXT 224

struct eit_sched_event {
    unsigned service_id, ts_id, event_id;
    long long start;            /* seconds since 1970-01-01 00:00 UTC */
    unsigned duration;          /* seconds */
    int rating;
    char title[EIT_SCHED_TITLE];
    char text[EIT_SCHED_TEXT];
};

struct eit_section_buffer {
    unsigned char buf[4096 + 188];
    int len, need, on, cc;
};

struct eit_service {
    unsigned service_id, ts_id, network_id;
    int have[2];                /* [0] present, [1] following */
    struct eit_event ev[2];
};

typedef struct eit {
    struct eit_section_buffer events, clock;
    struct eit_service service[EIT_MAX_SERVICES];
    int services;
    long long utc;              /* the broadcaster's clock when last seen, seconds since 1970 UTC; 0 = not seen */
    int local_offset;           /* seconds to add to UTC for local time, from the broadcast; valid if have_offset */
    int have_offset;
    char country[4];
    unsigned long sections, bad_sections;
    /* the schedule (see eit_schedule_want) */
    struct eit_sched_event sched[EIT_SCHED_MAX];
    int sched_count;
    unsigned sched_service;     /* 0 = every service */
    long sched_hours;           /* how far ahead to keep; 0 = the schedule is not kept */
    unsigned long sched_sections, sched_dropped;
    long long rough_now;        /* the latest start of a programme that is on: stands in for the clock until it is seen */
} eit_t;

void eit_init(eit_t *e);

/* one 188-byte transport packet (starting with its 0x47) */
void eit_feed(eit_t *e, const unsigned char *packet);

/* any number of bytes that are whole packets, as read from a stream that is already in step */
void eit_feed_many(eit_t *e, const unsigned char *packets, size_t bytes);

/* which: 0 = the present programme, 1 = the following one. Returns a pointer inside `e` (valid until the
 * next eit_feed), or NULL when nothing is known for that service yet. */
const struct eit_event *eit_get(const eit_t *e, unsigned service_id, int which);

/* Writes {"service":N,"now":{...},"next":{...}} for one service ("now"/"next" are null when unknown).
 * Each programme: "title", "text", "start" (seconds since 1970 UTC), "duration" (seconds), "rating".
 * Returns the length written, or -1 if `room` is too small. */
int eit_json(const eit_t *e, unsigned service_id, char *out, size_t room);

/* ---- the schedule: what is on later ----
 *
 * The same packets carry, more slowly, each service's programmes for the days ahead (the "schedule"
 * tables). They are kept only if asked for: which service (0 = every service in the packets fed) and
 * how many hours ahead of the broadcast's clock. Programmes that begin later than that are passed over.
 * The clock itself comes only every ten seconds or so; until it has been seen, the start of a programme
 * that is on now stands in for it, so collecting can begin within a second or two. With room for EIT_SCHED_MAX programmes,
 * one frequency's services for a day ahead fit; when it is full the nearer programmes are kept and
 * the furthest dropped (counted in sched_dropped). eit_init leaves the schedule switched off. */
void eit_schedule_want(eit_t *e, unsigned service_id, long hours);

/* The programmes of one service that are on at any time from `from` to `to` (seconds since 1970 UTC),
 * earliest first: pointers into `e`, valid until the next eit_feed. Returns how many (at most `max`). */
int eit_schedule(const eit_t *e, unsigned service_id, long long from, long long to,
                 const struct eit_sched_event **out, int max);

/* Writes {"service":N,"events":[{"title":..,"text":..,"start":..,"duration":..,"rating":..}, ...]}
 * for the same span. Returns the length written, or -1 if `room` is too small. */
int eit_schedule_json(const eit_t *e, unsigned service_id, long long from, long long to, char *out, size_t room);

/* Turns DVB text (EN 300 468 annex A) into UTF-8. Returns the length written, not counting the zero. */
int eit_text(const unsigned char *in, int n, char *out, int room);

#endif
