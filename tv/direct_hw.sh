#!/bin/sh
# Measures the direct path with the TV's hardware decoder on a recorded HD clip: the converter only takes
# the stream apart, the helper has the hardware decode it, deinterlaces on the graphics chip and shows it
# on the video plane with sound, at live pace for about 25 seconds.
# The pictures are behind whatever is on screen unless a see-through page is in front; the sound plays.
# Usage: direct_hw.sh <clip in /APPS/hdhr/samples> [output width] [output height] [source width] [source height] [h264|mpeg2]
CLIP=${1:-ch7s.ts}
W=${2:-1920}
H=${3:-1080}
SW=${4:-1920}
SH=${5:-1080}
CODEC=${6:-h264}
cd /APPS/hdhr || exit 1
if [ "$(ps -eo comm | grep -c '^ffmpeg$\|^tvgpu-helper$')" -gt 0 ]; then echo "a converter or helper is already running: not starting"; exit 0; fi
LP=""
for E in /proc/[0-9]*/environ; do
  LP=$(awk 'BEGIN{RS="\0"} /^LD_LIBRARY_PATH=/{sub(/^LD_LIBRARY_PATH=/,"");print;exit}' $E 2>/dev/null)
  [ -n "$LP" ] && break
done
export LD_LIBRARY_PATH="$LP"
rm -f /tmp/tvaudio /tmp/tvvideo
/usr/local/bin/busybox mknod /tmp/tvaudio p
/usr/local/bin/busybox mknod /tmp/tvvideo p
TVGPU_TIMES=1 TVGPU_AUDIO_FD=4 TVGPU_VIDEO_FD=6 ./tvgpu-helper hw $W $H $SW $SH $CODEC 4</tmp/tvaudio 6</tmp/tvvideo > /APPS/hdhr/direct.log 2>&1 &
HP=$!
./ffmpeg -nostdin -hide_banner -loglevel error -y -readrate 1 -i /APPS/hdhr/samples/$CLIP \
   -map 0:a:0 -c:a pcm_s16le -ar 48000 -ac 2 -f tvpcm pipe:3 \
   -map 0:v:0 -c:v copy -f tvpcm pipe:5 3>/tmp/tvaudio 5>/tmp/tvvideo > /APPS/hdhr/direct-conv.log 2>&1 &
P=$!
sleep 8
sh /APPS/hdhr/load_now.sh 2>/dev/null | sed -n 1,6p
sleep 5
kill $P
sleep 2
[ -d /proc/$P ] && kill -9 $P
sleep 1
[ -d /proc/$HP ] && { echo "the helper did not stop by itself: stopping it"; kill $HP; sleep 2; [ -d /proc/$HP ] && kill -9 $HP; }
rm -f /tmp/tvaudio /tmp/tvvideo
awk 'BEGIN{RS="[\r\n]"} /tvgpu-helper:/' /APPS/hdhr/direct.log | awk '{print substr($0,1,170)}' | awk '{l[NR]=$0} END{for(i=1;i<=NR;i++) if (i<=5 || i>NR-3) print l[i]}'
sed -n 1,3p /APPS/hdhr/direct-conv.log | awk '{print substr($0,1,170)}'
echo "left running: converters $(ps -eo comm | grep -c '^ffmpeg$'), helpers $(ps -eo comm | grep -c '^tvgpu-helper'); cpu temp $(cat /sys/class/thermal/thermal_zone0/temp)"
