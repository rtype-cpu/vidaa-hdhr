#!/bin/bash
# For the moment a picture is seen misbehaving on the TV: its state has to be caught before a
# channel change clears it. Reads only; saves nothing on the TV and does not disturb the picture.
#   TV_HOST=<tv> bash tools/catch_now.sh <ssh key> [HDHomeRun address]
# Shows: how many helpers, converters and relay processes there are and since when (two helpers at once
# would both be drawing on the video plane), what the page thinks it is playing, the HDHomeRun's tuners,
# the helper's newest counts and notes, and the newest lines the TV's own display code logged.
# Not for a release: a checking tool.
K=$1
BOX=$2
S="ssh -i $K -p ${TV_SSH_PORT:-8009} -o ConnectTimeout=8 root@$TV_HOST"
$S 'echo "TV time $(date +%H:%M:%S)"
echo "--- processes (pid, parent, running for, name)"
ps -eo pid,ppid,etime,comm,args | grep "tvgpu-helper\|ffmpeg\|hdhr-relay\|Launcher-hdhrtv" | grep -v grep | awk "{print \"   \" \$1, \$2, \$3, \$4, \$5, \$6, \$7, \$8, \$9}"
echo "--- page"
awk "{print \"   \" substr(\$0,1,260)}" /dev/shm/hdhr-page.json 2>/dev/null
echo "--- helper counts"
awk "BEGIN{RS=\"[\r\n]\"} /tvgpu-helper: [0-9]+ pictures shown|started:|picture rate|programme information/" /tmp/hdhr-direct.log | awk "{l[NR]=\$0} END{for(i=(NR>5?NR-4:1);i<=NR;i++) print \"   \" substr(l[i],1,170)}"
echo "--- helper notes, newest"
awk "{l[NR]=\$0} END{for(i=(NR>14?NR-13:1);i<=NR;i++) print \"   \" substr(l[i],1,150)}" /tmp/tvgpu-notes.log
echo "--- the display code, newest lines"
dmesg | grep "MI_DISP\|MI\]\[MUTE\|disp_photo\|FRC mode\|film mode\|vttv\|\[PQ\]" | awk "{l[NR]=\$0} END{for(i=(NR>10?NR-9:1);i<=NR;i++) print \"   \" substr(l[i],1,170)}"
echo "--- load $(cat /proc/loadavg), chip $(cat /sys/class/thermal/thermal_zone0/temp)"' 2>/dev/null
[ -n "$BOX" ] && echo "--- tuners" && curl -s -m 3 "http://$BOX/status.json" | python -c "
import sys, json
for t in json.load(sys.stdin):
    if len(t) > 1: print('   ', {k: v for k, v in t.items() if k != 'TargetIP'})"
