#!/bin/sh
# Measures the direct path on a recorded HD clip: the converter decodes it in software, the graphics
# helper deinterlaces it and puts it on the video plane with sound, at live pace, for about 25 seconds.
# Reports load, the converter's busiest threads and how many frames the helper had to skip.
# The pictures are behind whatever is on screen unless a see-through page is in front; the sound plays.
# Usage: direct_hd.sh <clip in /APPS/hdhr/samples> [output width] [output height]
CLIP=${1:-ch7s.ts}
W=${2:-1920}
H=${3:-1080}
cd /APPS/hdhr || exit 1
if [ "$(ps -eo comm | grep -c '^ffmpeg$')" -gt 0 ]; then echo "a converter is already running: not starting"; exit 0; fi
LP=""
for E in /proc/[0-9]*/environ; do
  LP=$(awk 'BEGIN{RS="\0"} /^LD_LIBRARY_PATH=/{sub(/^LD_LIBRARY_PATH=/,"");print;exit}' $E 2>/dev/null)
  [ -n "$LP" ] && break
done
export LD_LIBRARY_PATH="$LP"
export TVGPU_TIMES=1 TVGPU_AUDIO_FD=4
rm -f /tmp/tvaudio
/usr/local/bin/busybox mknod /tmp/tvaudio p
./ffmpeg -nostdin -hide_banner -y -readrate 1 -i /APPS/hdhr/samples/$CLIP \
   -map 0:v:0 -vf "tvgpu=w=$W:h=$H:display=1" -c:v mpeg2video -b:v 200k -g 25 -f mpegts /dev/null \
   -map 0:a:0 -c:a pcm_s16le -ar 48000 -ac 2 -f tvpcm pipe:3 3<>/tmp/tvaudio 4</tmp/tvaudio > /APPS/hdhr/direct.log 2>&1 &
P=$!
sleep 8
snap() { for T in /proc/$P/task/*; do awk '{n=$2; sub(/^\(/,"",n); sub(/\)$/,"",n); sub(/[#:].*/,"",n); print n, $14+$15}' $T/stat 2>/dev/null; done; }
snap > /tmp/hd_a.txt
sh /APPS/hdhr/load_now.sh 2>/dev/null | sed -n 1,6p
snap > /tmp/hd_b.txt
echo "converter threads over that time (cores, about 10 s):"
awk 'NR==FNR{a[$1]+=$2; next} {b[$1]+=$2} END{for (k in b) printf "   %.2f %s\n", (b[k]-a[k])/1000, k}' /tmp/hd_a.txt /tmp/hd_b.txt | sort -rn | awk '$1>=0.03' | sed -n 1,6p
rm -f /tmp/hd_a.txt /tmp/hd_b.txt
sleep 5
kill $P
sleep 2
[ -d /proc/$P ] && kill -9 $P
rm -f /tmp/tvaudio
awk 'BEGIN{RS="[\r\n]"} /Stream #0:0|tvgpu-helper|Parsed_tvgpu|rror|helper stopped|MI_|mi_/' /APPS/hdhr/direct.log | awk '{print substr($0,1,170)}' | awk '{l[NR]=$0} END{for(i=1;i<=NR;i++) if (i<=3 || i>NR-3) print l[i]}'
sleep 2
echo "left running: converters $(ps -eo comm | grep -c '^ffmpeg$'), helpers $(ps -eo comm | grep -c '^tvgpu-helper'); cpu temp $(cat /sys/class/thermal/thermal_zone0/temp)"
