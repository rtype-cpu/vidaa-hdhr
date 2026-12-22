# Picture rates and sizes: 50 and 60

Broadcasts come at two families of rate. Countries with 50 Hz mains send 25 interlaced frames a second
(50 fields) at 1920x1080 or 720x576, and sometimes 50 whole frames a second at 1280x720. Countries with
60 Hz mains send 29.97 interlaced frames a second (59.94 fields) at 1920x1080 or 480 lines in several
widths, or 59.94 whole frames at 1280x720. The graphics helper handles both families: it takes the rate
and the size from the stream, and nothing has to be set.

**How far each has been tried.** 50-a-second broadcasts are received live from a tuner and watched
in ordinary use. 59.94 has been watched on the TV's screen from recordings of two real North American broadcasts
(1080i and 480i, MPEG-2 with AC-3 sound), played through the installed Live TV HDHR with no frame skipped; it
has not been received live from a tuner, because only a DVB-T tuner has been available.

## The picture rate

The decoder's time stamps give the time from one frame to the next. Before the first picture is shown
the helper puts the first four frames in order of time, takes the shortest step between them, and
matches it to a broadcast rate. Later it changes its mind only when several frames in a row agree on
another rate.

| Frames arrive every | Taken as | Pictures shown for each frame | The display is told |
|---|---|---|---|
| 40 ms | 25 a second, interlaced | 2, 20 ms apart | 50 |
| 33.4 ms | 29.97 a second, interlaced | 2, 16.7 ms apart | 59.94 |
| 20 ms | 50 whole frames a second | 1 | 50 |
| 16.7 ms | 59.94 whole frames a second | 1 | 59.94 |
| 41.7 ms | 23.976 whole frames a second | 2, 20.9 ms apart | 50 |

Film carried in a 29.97 stream holds some frames for three fields and some for two; the shorter step is
the period, and the longer frames simply stay on screen.

The helper writes a line for each start in its notes, for example
`picture rate: 29.97 frames a second (interlaced), 2 pictures a frame, display told 59.94`.

For tests, `TVGPU_RATE=<frames a second>` fixes the rate and `TVGPU_DISPLAY_RATE=<pictures a second x
1000>` fixes what the display is told.

## The picture size

Started as `tvgpu-helper hw <out w> <out h> 0 0 <codec>`, the helper opens the decoder first, waits for
it to report the stream's size (the visible part, not the size rounded up to whole blocks), and sets
everything up for that. The relay starts it this way, so a channel of any size the decoder accepts
plays. Given a size instead of `0 0`, the helper starts a tenth to a third of a second sooner and stops
if the stream turns out to be another size.

In the decoder's picture the colour starts at the next 8192-byte boundary after the brightness. That
rule holds for every size tried: 1920x1088, 1440x1080, 1280x720, 736x576, 720x576, and 480 lines at
720, 704, 640, 544, 528 and 352 wide.

## Speed

Drawing a 1080-line picture takes about 14 ms. At 50 pictures a second there are 20 ms for it; at 59.94
only 16.7. It plays without skipped frames on an otherwise idle TV, but there is little to spare. 720p
at 59.94 takes about 12 ms a picture. [performance.md](performance.md) has the other figures.

## Making test clips without a 60-a-second broadcast

- `tools/ts_retime.py` rewrites a recording's time stamps so that the same pictures arrive 33.4 ms apart
  instead of 40. The result has no sound (sound cannot be retimed this way), and the helper then paces
  the pictures by the clock.
- The converter can re-encode a recording as MPEG-2 at a 60-a-second rate and size, for example:

      ffmpeg -i recording.ts -an -vf "scale=720:480:interl=1,setpts=N/(30000/1001)/TB" -r 30000/1001 \
             -c:v mpeg2video -flags +ildct+ilme -b:v 6M -g 15 -f mpegts ntsc-480i.ts

- `tv/rate_test.sh`, run on the TV, plays a clip for about 20 seconds through a helper kept in a folder
  of its own and prints the helper's rate line and its count of pictures shown and frames skipped.
- A test build can play a recording through the installed Live TV HDHR in place of a channel
  ([page-tests.md](page-tests.md)).

## Limits

- No live 60-a-second broadcast has been received (see the top of this page).
- 1280x720 at 59.94 plays without skipped frames from re-encoded clips, but nobody has watched it on
  the screen.
- Whether the TV switches its panel to 60 Hz or converts 59.94 to its own rate is not known.
- Bottom-field-first material has not been tried.
- North American captions and programme tables are read by separate readers that are not yet connected
  ([captions.md](captions.md)).
