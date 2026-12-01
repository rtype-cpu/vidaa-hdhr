# Performance

Figures for the one TV this was built on: Hisense 100U7 (MediaTek MT9655, four Cortex-A73 cores at
1.8 GHz, Mali-G57), firmware V02.09.50U.Q0311. "Whole TV" is the share of all four cores in use by
everything running, sampled over ten seconds while a channel plays.

## Processor use

| What is on | Whole TV |
|---|---|
| Home screen, nothing playing | about 14% |
| A standard-definition channel | about 21% |
| A high-definition channel | 23 to 28% |
| A standard-definition channel with the Standard picture effect | about 25% |

While a channel plays, the converter uses less than a twentieth of one core (it only takes the stream
apart and decodes the sound) and the graphics helper about a quarter of one core. The pictures are
decoded by the TV's hardware decoder and drawn by its graphics chip, which is why the processor has so
little to do.

For comparison, an earlier way of showing SD, which sent pictures through the TV's hardware encoder to
its own media player, ran the whole TV at about 56%. The relay still has it (`?size=1080&gpu=1`); the
settings no longer offer it.

The main processor sits at 62 to 66 °C while a channel plays (63 °C on the Home screen); the TV's own
"hot" mark is 80 °C. Read `thermal_zone0` for this. `thermal_zone1` reads about 35 °C higher in every
state, a cold start included, so it is not a temperature to act on.

## Drawing time for each picture

The graphics chip draws every picture shown: two for each interlaced frame. At 50 pictures a second
there are 20 ms for each; at 59.94 there are 16.7 ms.

| Source | Drawing time a picture |
|---|---|
| 576 or 480 lines, scaled to 1920x1080 | 8 to 10 ms |
| The same with the Standard picture effect | 15 to 16 ms |
| 1920x1080 interlaced | about 14 ms |
| 1280x720 whole frames | about 12 ms |

High definition at 59.94 pictures a second therefore has little to spare. It plays without skipping
frames on an otherwise idle TV; a busier TV could tip it over.

The Animation picture effect works on whole frames, not fields: its nine passes take about 31 ms for
each frame, against the 40 ms a 25-a-second frame allows. It is offered for standard-definition
channels only.

## Starting a channel

- The first picture appears 1 to 2.5 seconds after a channel is chosen, and stands still for half a
  second before it moves. That half second is the margin that keeps pictures ahead of the sound.
- A channel that is not broadcasting is reported after about 3 seconds.
- Now and next for the channel being watched arrives with the stream; for a channel on another
  frequency it takes a few seconds on a spare tuner ([now-and-next.md](now-and-next.md)).

## Measuring it yourself

- `tv/load_now.sh`, run on the TV, prints the whole TV's processor use, the busiest programs and the
  temperature over ten seconds.
- With `TVGPU_TIMES=1` in its environment the graphics helper prints, every 500 pictures, how many it
  has shown, how many frames it skipped as late, and the drawing time a picture.
- Saving pictures for checking (`tools/shot.py`, test builds only) holds the helper up for a moment and
  costs a few skipped frames. Do not measure while saving.
