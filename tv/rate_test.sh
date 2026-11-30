#!/bin/sh
# Plays a recorded clip through a helper under test, for about 20 seconds, and prints what the helper said.
# For checking picture rates and sizes without disturbing the installed Live TV: the helper is taken from
# the folder given, the converter from /APPS/hdhr.
#
#   rate_test.sh <folder with tvgpu-helper> <clip> <source width> <source height> <h264|mpeg2> <sound|nosound> [NAME=value ...]
#
# "nosound" is for clips made by tools/ts_retime.py, which have no sound: the helper then paces the
# pictures by the clock. Extra NAME=value words are given to the helper as environment (TVGPU_RATE=29.97).
DIR=$1; CLIP=$2; SW=$3; SH=$4; CODEC=$5; SOUND=$6
shift 6
cd "$DIR" || exit 1
if [ "$(ps -eo comm | grep -c '^ffmpeg$\|^tvgpu-helper$\|^Launcher-hdhrtv$')" -gt 0 ]; then echo "Live TV, a converter or a helper is running: not starting"; exit 0; fi
LP=""
for E in /proc/[0-9]*/environ; do
  LP=$(awk 'BEGIN{RS="\0"} /^LD_LIBRARY_PATH=/{sub(/^LD_LIBRARY_PATH=/,"");print;exit}' $E 2>/dev/null)
  [ -n "$LP" ] && break
done
export LD_LIBRARY_PATH="$LP"
for V in "$@"; do export "$V"; done
rm -f /tmp/rt-audio /tmp/rt-video
/usr/local/bin/busybox mknod /tmp/rt-video p
if [ "$SOUND" = sound ]; then
  /usr/local/bin/busybox mknod /tmp/rt-audio p
  TVGPU_TIMES=1 TVGPU_AUDIO_FD=4 TVGPU_VIDEO_FD=6 ./tvgpu-helper hw 1920 1080 $SW $SH $CODEC 4</tmp/rt-audio 6</tmp/rt-video > "$DIR/helper.log" 2>&1 &
  HP=$!
  /APPS/hdhr/ffmpeg -nostdin -hide_banner -loglevel error -y -readrate 1 -i "$CLIP" \
     -map 0:a:0 -c:a pcm_s16le -ar 48000 -ac 2 -f tvpcm pipe:3 \
     -map 0:v:0 -c:v copy -f tvpcm pipe:5 3>/tmp/rt-audio 5>/tmp/rt-video > "$DIR/conv.log" 2>&1 &
else
  TVGPU_TIMES=1 TVGPU_VIDEO_FD=6 ./tvgpu-helper hw 1920 1080 $SW $SH $CODEC 6</tmp/rt-video > "$DIR/helper.log" 2>&1 &
  HP=$!
  /APPS/hdhr/ffmpeg -nostdin -hide_banner -loglevel error -y -readrate 1 -i "$CLIP" \
     -map 0:v:0 -c:v copy -f tvpcm pipe:5 5>/tmp/rt-video > "$DIR/conv.log" 2>&1 &
fi
P=$!
sleep 14
cat /dev/shm/tvgpu-clock 2>/dev/null | awk '{print "clock file: " $0}'
sleep 4
kill $P
sleep 2
[ -d /proc/$P ] && kill -9 $P
sleep 1
[ -d /proc/$HP ] && { echo "the helper did not stop by itself: stopping it"; kill $HP; sleep 2; [ -d /proc/$HP ] && kill -9 $HP; }
rm -f /tmp/rt-audio /tmp/rt-video
awk 'BEGIN{RS="[\r\n]"} /tvgpu-helper:/' "$DIR/helper.log" | awk '{print substr($0,1,190)}' | awk '{l[NR]=$0} END{for(i=1;i<=NR;i++) if (i<=14 || i>NR-4) print l[i]}'
sed -n 1,3p "$DIR/conv.log" | awk '{print substr($0,1,170)}'
[ -e /dev/shm/tvgpu-clock ] && echo "the clock file was left behind"
echo "left running: converters $(ps -eo comm | grep -c '^ffmpeg$'), helpers $(ps -eo comm | grep -c '^tvgpu-helper')"
