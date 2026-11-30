# North American broadcasts: captions and programme information

Countries with 60-a-second broadcasts (ATSC) carry neither teletext subtitles nor the DVB programme
tables, so `relay/subs.c` and `relay/eit.c` find nothing there. Two more readers do the same jobs for
those broadcasts:

- `relay/cc608.c`: closed captions (CEA-608), which travel inside the video stream;
- `relay/psip.c`: the channel names and numbers and the programme on now and next, from the ATSC
  programme tables (PSIP).

**Both readers work on recordings and are not yet connected to the relay or the page.** No ATSC
HDHomeRun has been tried. Pictures and sound of such broadcasts do play
([sixty.md](sixty.md)); what is missing for them is captions and programme names on screen.

## Recordings to check against

The TSDuck project publishes captures of real broadcasts for testing, at
`https://tsduck.io/streams/usa-atsc/`: one-minute recordings of whole United States broadcast
frequencies, 147 MB each. The readers are checked against those. They are other people's broadcasts:
they are not in this repository and must not be added to it.

What such broadcasts are like:

- Video is MPEG-2: 1920x1080 interlaced at 29.97 frames a second, and 704x480 or 720x480 interlaced at
  29.97 for the smaller channels, with pixel shapes that make them 16:9.
- Sound is AC-3, announced in the stream's tables as stream type 0x81, which DVB broadcasts do not use.
- Each frequency carries four or so services, numbered for viewers as 7.1, 7.2 and so on.

## Captions (`relay/cc608.c`)

The caption bytes come two for each field, in user data marked "GA94" attached to each picture. Because
pictures are sent in a different order from the one they are shown in, the reader holds back the bytes
of a picture that is shown later, or the words come out scrambled. It decodes the first caption channel
(CC1): captions that appear whole (pop-on), captions that scroll up a line at a time (roll-up, used for
live programmes) and ones written straight onto the screen (paint-on), with their rows, columns,
colours, italics and underlining.

```c
#include "cc608.h"

static void show(void *user, const struct cc608_page *page)
{
    /* page->runs == 0: clear. Otherwise runs of text with row 1-15, col 0-31, colour, italic, underline. */
}

static cc608_t s;

cc608_init(&s, 0, show, NULL);          /* 0 = the first programme in the stream */
cc608_feed_many(&s, buffer, bytes);     /* 188-byte packets, any PIDs */
```

- The callback and `cc608_json()` have the same form as the teletext reader's, so the page can draw
  both the same way. The grid is 15 rows of 32 columns (teletext: 23 of 40), meant for the middle
  four fifths of the picture.
- `page->pts` is the time stamp of the picture the caption arrived with, on the same clock as the
  helper's clock file. Roll-up captions change with every pair of letters, about thirty times a second
  while someone is speaking: the page should simply redraw.
- On the captures it reads pop-on captions in English and in Spanish (accented letters right), roll-up
  captions in upper and mixed case, and sound-effect captions, all in order.

Not read: the second caption channel and the text channels; the newer CEA-708 captions sent beside
these (a broadcast with captions must carry the 608 form too); captions in H.264 video are read by the
same code but no H.264 capture with captions was available to check it.

```sh
bash tools/hostcc -O2 -Wall -o cc608_test tools/cc608_test.c relay/cc608.c
./cc608_test capture.ts 4         # programme 4: each caption with its time, row, column and colour
```

## Programme information (`relay/psip.c`)

The tables are on packet number 0x1FFB (which packets hold what, the channel table, the clock) and on
the packet numbers that table names for the first three hours of programmes and for their descriptions.

```c
#include "psip.h"

static psip_t p;                        /* about 150 KB: keep it static */

psip_init(&p);
psip_feed_many(&p, buffer, bytes);      /* a whole frequency's packets */

const struct psip_channel *c = psip_find(&p, program_number);    /* name "KUED-HD", number 7.1 */
const struct psip_event *now = psip_get(&p, program_number, 0);
const struct psip_event *next = psip_get(&p, program_number, 1);
psip_json(&p, program_number, json, sizeof(json));   /* same form as eit_json, plus "name" and "number" */
```

- "Now" is chosen by the broadcast's own clock, so a recording gives the answer for when it was made.
- On the captures it gives each frequency's channels with their names and numbers, the programme on now
  and the next, and descriptions where they are sent.
- Text sent in the standard's compressed form is not read; such strings come out empty and are counted.

```sh
bash tools/hostcc -O2 -Wall -o psip_test tools/psip_test.c relay/psip.c
./psip_test capture.ts
```

## What connecting them needs

- **Which reader to use** follows from the stream: a service with a teletext stream gets `subs.c`; one
  whose video carries GA94 caption bytes gets `cc608.c`. Feeding both readers the same packets and
  using whichever speaks is the simple way. For programme information the HDHomeRun's own description
  says which kind it is (its firmware name holds "dvbt" or "atsc").
- **Sound tracks**: the relay's list of a channel's sound tracks does not count stream type 0x81
  (AC-3), so the settings panel would not offer a choice between such tracks.
- **Where the programme tables can be read from an ATSC HDHomeRun** is not known. On the DVB model
  the single-channel address leaves the programme tables out unless the tuner is asked for them
  ([hdhomerun-control.md](hdhomerun-control.md)); the ATSC model may or may not pass 0x1FFB on a
  single channel.
- **Channel numbers**: viewers there know channels as 7.1, 7.2; the HDHomeRun's list gives them that way
  too (its GuideNumber), so the page's number entry needs to allow a point.
- **An ATSC HDHomeRun has not been tried.** Everything above the readers is untested for it.
