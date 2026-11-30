# Subtitles

`relay/subs.c` reads teletext subtitles out of the transport stream and hands each one over as text:
a few runs, each with its row, starting column and colour.

It is part of the relay, and the page draws what it reads: subtitles are switched on in the settings
panel (Right), or by entering 460 on the number buttons. Each subtitle is shown at the time the
broadcast stamps on it, within about 0.2 seconds. On live programmes the broadcaster's own captions run
several seconds behind the speech; that lag is in the broadcast.

## What the broadcasts carry

Every Australian DVB-T service declares a **teletext** stream with a subtitle page, page 801. None
carries DVB picture subtitles. The teletext stream is in the ordinary channel address
(`/auto/v<channel>`), so the relay receives it with the channel.

The text sits in boxes on a 40-column, 25-row teletext page, almost always double height, with a
colour for each speaker. When nobody is speaking the stream carries filler and the page is empty.
Live programmes send "rolling" captions: the same rows again and again, a word or two longer each time.

## Using it

```c
#include "subs.h"

static void show(void *user, const struct subs_page *page)
{
    /* page->runs == 0 means: clear the subtitles */
    for (int i = 0; i < page->runs; i++)
        printf("row %d col %d colour %d: %s\n", page->run[i].row, page->run[i].col,
               page->run[i].colour, page->run[i].text);
}

static subs_t s;                        /* keep it static, not on the stack */

subs_init(&s, 0, show, NULL);           /* 0 = the first programme in the stream */
subs_feed_many(&s, buffer, bytes);      /* 188-byte packets, any PIDs */
```

- The reader finds the teletext stream and the subtitle page from the stream's own tables.
  `subs_set_stream()` sets them by hand instead.
- The callback is called once for each change: a new subtitle, or an empty one to clear the screen.
  A subtitle the broadcaster sends again unchanged is not handed over twice.
- `page->pts` is the stream's time stamp for the subtitle, in units of 1/90000 second, on the same
  clock as the pictures and sound of that service; -1 if the stream gave none. The pictures reach the
  screen later than the stream arrives, so showing a subtitle the moment it is read would put it ahead
  of the speech: the relay holds each one until the picture with that time is shown, going by the
  helper's clock file, and the page draws it when the relay hands it over.
- `subs_json()` writes one subtitle as `{"pts":N,"lines":[{"row":..,"col":..,"colour":..,"tall":..,"text":".."}]}`.

### Drawing it

Rows run 1 to 23 from the top and columns 0 to 39 from the left, on a page meant to fill the 4:3 middle
of the picture. A straightforward way to draw it: one absolutely placed line of text for each run, at `top = row / 25` of the height, in a fixed-width font, on a black background, in the
run's colour (0 black, 1 red, 2 green, 3 yellow, 4 blue, 5 magenta, 6 cyan, 7 white). A `tall` run is
double height and fills its row and the one below. Subtitles are centred by the broadcaster with
leading spaces, which is what `col` reports; centring each line and ignoring `col` looks tidier and
loses nothing for ordinary subtitles.

## What is not handled

- **Accents and other alphabets.** The thirteen national-variant characters of the Latin set are
  mapped (English, German, Swedish and Finnish, Italian, French, Spanish and Portuguese, Czech and
  Slovak, as the page header says). The enhancement packets that carry further accents and non-Latin
  alphabets are not read. Only English subtitles have been seen.
- **DVB picture subtitles** (used in much of Europe). A service with those and no teletext gives
  nothing.
- **Block graphics** inside a subtitle box come out as spaces.

## Trying it on a recording

```sh
curl -o channel.ts "http://<HDHomeRun>:5004/auto/v<channel>?duration=30"
bash tools/hostcc -O2 -Wall -o subs_test tools/subs_test.c relay/subs.c
./subs_test channel.ts            # each subtitle with its time, row, column and colour
./subs_test channel.ts 0 json     # as the relay would pass it on
```

The last line it prints counts the teletext lines read and how many were damaged. A channel that
carries only filler is what a programme without subtitles looks like.

Recordings are broadcast material: do not commit them (`*.ts` is ignored by git).
