/* Now and next for North American (ATSC) broadcasts: reads the broadcaster's programme information,
 * which there is carried in its own set of tables (PSIP, ATSC A/65) and not in the DVB ones that
 * eit.c reads.
 *
 * Feed 188-byte transport packets of a whole broadcast frequency, any packets in any amount. Then ask
 * for the programme on now and the one after it for a service by its programme number, and for the
 * service's name and its two-part channel number (5.1, 5.2 ...).
 *
 * The tables are on packet number 0x1FFB (the list of tables, the channel table and the clock) and on
 * the packet numbers that list names for the first three hours of programmes and their descriptions.
 * Whether an HDHomeRun's single-channel address passes them on for an ATSC model is not known here: see
 * docs/captions.md.
 *
 * No memory is allocated. Not thread safe: one structure, one thread at a time.
 */
#ifndef LIVETV_PSIP_H
#define LIVETV_PSIP_H

#include <stddef.h>

#define PSIP_MAX_CHANNELS 24
#define PSIP_EVENTS 8           /* programmes remembered for each channel (the first three hours hold a few) */
#define PSIP_TITLE 192
#define PSIP_TEXT 512

struct psip_event {
    unsigned event_id;
    long long start;            /* seconds since 1970-01-01 00:00 UTC */
    unsigned duration;          /* seconds */
    char title[PSIP_TITLE];
    char text[PSIP_TEXT];       /* the description, if the broadcast sends one and it has been seen */
};

struct psip_channel {
    unsigned program;           /* the service's programme number in this transport stream */
    unsigned source_id;         /* what the programme tables call it */
    unsigned major, minor;      /* the channel number viewers know: major.minor */
    char name[32];              /* the short name, up to seven characters */
    int events;
    struct psip_event ev[PSIP_EVENTS];
};

struct psip_section_buffer {
    unsigned char buf[4096 + 188];
    int len, need, on, cc;
    unsigned pid;
};

typedef struct psip {
    struct psip_section_buffer base, events, texts;
    struct psip_channel channel[PSIP_MAX_CHANNELS];
    int channels;
    long long utc;              /* the broadcaster's clock when last seen, seconds since 1970 UTC; 0 = not seen */
    int gps_offset;             /* seconds the broadcast's clock (GPS time) is ahead of UTC, as it states */
    unsigned long sections, bad_sections, packed_text;
} psip_t;

void psip_init(psip_t *p);
void psip_feed(psip_t *p, const unsigned char *packet);
void psip_feed_many(psip_t *p, const unsigned char *packets, size_t bytes);

/* the channel with this programme number, or NULL if the channel table has not listed it (yet) */
const struct psip_channel *psip_find(const psip_t *p, unsigned program);

/* which: 0 = the programme on now, 1 = the one after it, by the broadcast's own clock (if the clock has
 * not been seen: the first two listed). NULL when not known. The answer is a copy kept inside the reader
 * until the next psip_get for the same `which`. */
const struct psip_event *psip_get(const psip_t *p, unsigned program, int which);

/* Writes {"service":N,"name":"..","number":"5.1","now":{..},"next":{..}} in the same form as eit_json.
 * Returns the length written, or -1 if `room` is too small. */
int psip_json(const psip_t *p, unsigned program, char *out, size_t room);

#endif
