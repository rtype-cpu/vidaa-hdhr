# Picture shape (4:3 or wide)

`relay/shape.c` reads from the video stream itself what shape its pictures are meant to be shown in, so
that a 4:3 programme need not be set by hand with the Yellow button.

It is part of the relay. The shape the stream states is what a standard-definition channel is shown in,
unless the viewer chooses otherwise with Yellow, which is remembered for that channel.

## Why it is needed, and what broadcasts say

A 720x576 picture can hold a wide (16:9) programme or a 4:3 one. The size is the same; the stream states
the shape of a pixel, and that tells them apart. The helper stretches every picture to the full width
unless told otherwise (`TVGPU_SHAPE=43`), which makes a 4:3 picture look wide and squat.

On Australian channels, MPEG-2 and H.264 alike:

- Every service states 16:9: the standard-definition channels as 720x576 with pixels 16:11 or 64:45, the
  high-definition ones as 1920x1080 with square pixels.
- Some carry the broadcaster's "active format" code as well, normally 8 ("the whole picture"). When
  such a channel shows an old 4:3 programme it usually keeps the 16:9 frame and puts black bars in the
  picture itself, with code 9: nothing then needs changing.

So on these channels the reader mostly confirms "wide". It earns its place on channels and in countries
that switch the stated shape between programmes, and it gives two more facts: whether a stream holds
whole frames or may be interlaced, and the frame rate the stream states. A programme stated as 4:3 has
not been met on a live channel.

## Using it

```c
#include "shape.h"

static void changed(void *user, const struct shape_info *i)
{
    /* i->shape: 43 = show 4:3 with bars at the sides, 169 = wide, 0 = the stream does not say */
}

static shape_t s;

shape_init(&s, 0, changed, NULL);       /* 0 = the first programme in the stream */
shape_feed_many(&s, buffer, bytes);     /* 188-byte packets, any PIDs */
```

- The callback comes once when the shape is first known (within the first second of a stream: the
  headers repeat about twice a second) and again whenever anything in the report changes.
- `shape_json()` writes one report as
  `{"codec":264,"width":720,"height":576,"pixel":[16,11],"shape":169,"interlaced":1,"rate":[25,1],"afd":8}`.
- H.264 sizes are the coded ones, in whole blocks: 1080 lines come out as 1088.
- The reader looks at the first 2 KB of each picture only, where the headers are.

## What is not handled

- H.265 and other codings: nothing is reported.
- The stream's own cropping in H.264 (only the 1088-to-1080 case is allowed for when working out the
  shape).
- Active format codes inside MPEG-2 user data are read only when marked the DVB way ("DTG1"); the
  North American marking ("GA94" bar data) is not read.

## Trying it on a recording

```sh
bash tools/hostcc -O2 -Wall -o shape_test tools/shape_test.c relay/shape.c
./shape_test channel.ts            # one line each time the report changes
./shape_test channel.ts 0 json     # as the relay would pass it on
```

For example, from a standard-definition MPEG-2 channel and a high-definition H.264 one:

    MPEG-2 720x576, pixels 64:45, picture 16:9, may be interlaced, 25.000 frames a second, active format 8
    H.264 1920x1088, pixels 1:1, picture 16:9, may be interlaced, 25.000 frames a second
