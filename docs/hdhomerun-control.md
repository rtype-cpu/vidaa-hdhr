# The HDHomeRun's control port

`relay/hdhrctl.c` is a small client for the HDHomeRun's control protocol (TCP port 65001): it reads and
sets named values such as `/tuner1/status` and `/tuner1/filter`. The relay uses it for one thing: making
the tuner that is playing a channel pass the broadcaster's programme information as well, so that
now-and-next and the schedule are read from the stream being watched and no second tuner is borrowed.

Tried on an HDHomeRun CONNECT QUATRO with DVB-T firmware. No other model or firmware has been tried.

## Why it is needed

An ordinary channel stream (`http://<box>:5004/auto/v<channel>`) carries only that channel's own
packets. The programme information is on packet number 0x12 and the broadcast clock on 0x14, and the
HDHomeRun leaves both out. Each tuner has a filter, the list of packet numbers it passes on, and the
control port can widen it while the stream plays. The packets then arrive in the same stream, which does
not break or pause: about 300 to 500 packets a second, roughly 0.5 to 0.7 Mbit/s more.

## What a tuner says about itself while it serves a stream

| Name | Example of the value |
|---|---|
| `/tuner1/status` | `ch=t7dvbt:543500000 lock=t7dvbt ss=100 snq=100 seq=100 bps=3424608 pps=303` |
| `/tuner1/channel` | `t7dvbt:543500000` |
| `/tuner1/program` | `549` |
| `/tuner1/filter` | `0x0000 0x0107 0x0910-0x0912 0x0915 0x0975 0x157c` |
| `/tuner1/streaminfo` | every programme on the frequency with its name, then `tsid=` and `onid=` |
| `/tuner1/lockkey` | the address of whoever holds the tuner's lock, or `none` |
| `/tuner1/target` | `http://<address>:<port>` of the stream's receiver, or `none` |

Which tuner a stream is on comes back with the stream itself, in the header
`X-HDHomeRun-Resource: tuner1`.

## The lock

A tuner serving an HTTP stream is locked by the HDHomeRun itself, and the lock decides what the control
port accepts:

- **Setting the filter is refused while that lock is on**: `ERROR: resource locked by <address>`, even
  from the address that opened the stream.
- **With the lock forced open it is accepted.** Setting `/tuner1/lockkey` to `force` answers `none`;
  the filter can then be set to the old list plus `0x0012` and `0x0014`, in ascending order.
- **A tuner left unlocked can be taken away.** The HDHomeRun gives an unlocked tuner to the next request
  for a channel and closes the stream that was on it, even when other tuners are free.
- **Locked again with a key of our own, it is safe.** After the filter is set, `/tuner1/lockkey` is set
  to a number. The stream keeps playing, and other devices are given other tuners; with every tuner in
  use a further request is refused as it should be (HTTP 503, `X-HDHomeRun-Error: 805 All Tuners In
  Use`).
- **A lock of ours left on an idle tuner blocks that tuner**: the HDHomeRun will not give it to anyone.
  It is released by setting `lockkey` to `none` together with the key, or with `force`. Releasing with
  the wrong key gives no error and leaves the lock on. Left alone, the HDHomeRun drops an abandoned lock
  by itself after about half a minute.

The filter stays as set for the life of the stream. A new channel is a new stream with the HDHomeRun's
own filter again.

## What the relay does

1. At each channel start it reads the tuner's name from the stream's answer, and in a small process off
   to the side (the picture never waits on it) forces that tuner's lock, sets the wider filter, and
   locks the tuner with its own key.
2. It reads the programme information as the stream goes by and takes those packets out again before
   the converter.
3. When the stream ends it releases the lock with the key.
4. Whenever a viewer goes, and when the relay itself stops, the lock is released again in case the
   stream's own process could not do it. When the relay starts, it opens any lock of its own left on
   an idle tuner by an unclean end.

If the control port cannot be reached or the HDHomeRun refuses, nothing is lost: the channel plays as
it would have, and programme information is read from a spare tuner on the whole frequency instead
([now-and-next.md](now-and-next.md)).

## Using the client

```c
#include "hdhrctl.h"

const char *box = "...";        /* the HDHomeRun's address, as the relay found it */
char value[512];
int r = hdhrctl_get(box, "/tuner1/status", value, sizeof(value), 2000);
/* 0: value holds the answer.  1: the box answered with an error; its words are in value.
   -1: no answer within the time. */

unsigned pids[2] = { 0x12, 0x14 };
r = hdhrctl_add_pids(box, "tuner1", pids, 2, 731942, value, sizeof(value), 350);
/* reads the tuner's filter, forces the lock open, sets the filter with ours added, and locks the tuner
   again with the key (731942 here: any number but 0).
   0: done (or they were being passed already, and nothing was touched).  1: refused.  -1: not reachable. */

hdhrctl_release(box, "tuner1", 731942, 350);     /* when the stream ends: always */
hdhrctl_release_stale(box, 4, 350);              /* at start: opens locks of ours left on idle tuners */
```

Each call opens a connection, asks once and closes; on a home network a call takes a few milliseconds.

## Trying it

```sh
bash tools/tvcc -O2 -Wall -o hdhrctl_test tools/hdhrctl_test.c relay/hdhrctl.c     # for the TV
./hdhrctl_test <box> help                       # the names it knows
./hdhrctl_test <box> /sys/model /tuner0/status
./hdhrctl_test <box> add tuner1 731942 0x12 0x14   # while a stream is playing on tuner1
./hdhrctl_test <box> release tuner1 731942
./hdhrctl_test <box> stale 4
```

The client uses ordinary network sockets as Linux has them, so the test tool is built for the TV (or any
Linux machine), not with the Windows PC compiler.

The packet format is taken from the description in Silicondust's published library headers; none of
their code is used.
