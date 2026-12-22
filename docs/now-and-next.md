# Now and next, and the broadcast's schedule

`relay/eit.c` reads the broadcaster's own programme information out of the transport stream: for each
service, the programme on now and the one that follows, with title, start time, length, a short
description and the parental rating, and the schedule for the days ahead. No internet, no account, no
guide subscription.

It is part of the relay: the page asks `GET /nownext/<channel>` for the banner and the channel list, and
`GET /schedule/<channel>` for the guide panel. It reads DVB broadcasts; North American (ATSC) programme
tables are another reader's job ([captions.md](captions.md)).

## Where the information is

DVB broadcasts carry an "event information table" on packet number 0x12. Each frequency carries the
table for every service on that frequency: now-and-next repeated every second or two, the schedule more
slowly. The broadcast clock is on packet 0x14, about once in ten seconds.

| HDHomeRun address | Carries packet 0x12? |
|---|---|
| `/auto/v<channel>`: one channel, as Live TV HDHR plays it | Not by itself: the HDHomeRun passes on only that channel's own packets |
| `/auto/ch<frequency in Hz>`: a whole frequency | Yes, with the clock as well |

The frequency of each channel is in the HDHomeRun's `lineup.json?tuning` (`Frequency`), and the
service's number is `ProgramNumber`.

## How the relay gets it

- **For the frequency being watched: from the stream itself.** At a channel start the relay asks the
  playing tuner, on its control port, to pass packets 0x12 and 0x14 too
  ([hdhomerun-control.md](hdhomerun-control.md)). It reads them as the stream goes by and keeps
  now-and-next and the schedule of every channel on that frequency up to date. No second tuner is used.
- **For a channel on another frequency: a spare tuner for a few seconds.** The relay reads
  `/auto/ch<frequency>` on a free tuner, a few seconds for now-and-next and about ten for a schedule,
  and closes it. The answer is kept until the present programme ends. This is also what happens when
  the control port refuses.

A frequency carries its own services only, so what is on every channel needs a look at each frequency
in turn.

For the guide panel the relay keeps the next 14 hours of each channel's schedule in a small file, one
for each channel, and uses it for three hours before reading the broadcast again.

## How fast it arrives, and how far ahead it reaches

Measured on the five Australian networks:

- Now and next for any service on a frequency: within about two seconds.
- The next 24 hours of any service: complete after at most 13 seconds of reading. Each service has its
  turn in the cycle, so some are complete after 4.
- The networks send about a week ahead (five to seven and a half days); a week of a network's main
  channel arrives within two and a half minutes.
- A few services, radio and data ones, send now-and-next only and no schedule.

## Using the reader

```c
#include "eit.h"

static eit_t e;                        /* about 350 KB; keep it static, not on the stack */

eit_init(&e);
eit_feed_many(&e, buffer, bytes);      /* 188-byte packets, any PIDs; call as often as data arrives */

const struct eit_event *now = eit_get(&e, program_number, 0);
const struct eit_event *next = eit_get(&e, program_number, 1);
if (now)
    printf("%s, started %lld, %u s long\n", now->title, now->start, now->duration);

char json[4096];
eit_json(&e, program_number, json, sizeof(json));    /* {"service":..,"now":{..},"next":{..}} */
```

- `start` is seconds since 1970 in UTC; the page shows it in the TV's own time zone.
- `e.utc` is the broadcaster's clock when last seen, and `e.local_offset` the broadcast's own offset
  for local time, where the stream carries them.
- `rating` is the minimum age the broadcast gives (0 when it gives none). Australian broadcasters use
  the ages as codes for their own classifications.
- Text is turned into UTF-8 from the DVB default table and the tables a selector byte asks for
  (Latin-1, Latin-9, UTF-8, two-byte Unicode). Other tables come out with `?` for their letters above
  ASCII. The compressed text some UK broadcasts use is not read.
- No memory is allocated. A damaged section fails its checksum and is dropped; `e.bad_sections` counts
  them.

### The schedule

```c
eit_schedule_want(&e, 0, 24);          /* every service in the packets fed, 24 hours ahead; 0 hours = off */
eit_feed_many(&e, buffer, bytes);

const struct eit_sched_event *list[64];
int n = eit_schedule(&e, program_number, from, to, list, 64);     /* earliest first */
eit_schedule_json(&e, program_number, from, to, json, sizeof(json));
/* {"service":549,"events":[{"title":"..","text":"..","start":..,"duration":..,"rating":..}, ...]} */
```

- There is room for 640 programmes over all services, with shorter room for the words than now-and-next
  has (95 bytes of title, 223 of description). When it is full the nearest programmes are kept and the
  furthest dropped. A day ahead for every service of one frequency takes 220 to 420 of the places; for
  a week of one service, ask for that service only.
- Collecting can begin before the broadcast's clock has been seen: the start of a programme that is on
  now stands in for it.
- A programme is kept if it is still on or begins within the hours asked for; `eit_schedule()` returns
  those on at any time in the span given.

## Trying it on a recording

```sh
curl -o mux.ts "http://<HDHomeRun>:5004/auto/ch<frequency>?duration=8"
bash tools/hostcc -O2 -Wall -o eit_test tools/eit_test.c relay/eit.c
./eit_test mux.ts                 # every service: now and next
./eit_test mux.ts 1312 json       # one service, as the relay passes it on
```

The recording uses one of the HDHomeRun's tuners for the eight seconds. `tools/eit_capture.py` records
only the programme-information packets of a frequency, with a note of how much had arrived after each
second, and `tools/eit_sched_test.c` reads the schedule out of such a recording.

Recordings are broadcast material: do not commit them (`*.ts` is ignored by git).
