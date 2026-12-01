#!/bin/sh
# Which picture category does the TV give a stream? Runs on the TV while tools/tvtype_trials.html is open
# in a tile: presses the number of a trial on the remote's input device with the picture processing's
# debug text switched on (level MADI names the category: "[Load PQ] Panel index=.., Source index=N";
# the names of the 215 categories are in /vendormodel/pq/Main_Text.bin), records the kernel log, presses
# 0 to stop, and prints the distinct lines. Files go to /APPS/hdhr/trials, which must exist.
#   tv_category.sh <trial 1-9> <level: MADI, INF, ALL ...> [seconds]
# Not for a release: a checking tool.
N=$1
LV=$2
T=${3:-8}
EV=$(awk '/^N: Name=/{ir = ($0 ~ /IR Receiver/)} /^H: Handlers=/ && ir {for (i = 1; i <= NF; i++) if ($i ~ /^event[0-9]+$/) {print $i; exit}}' /proc/bus/input/devices)
key() {
  printf "\\000\\000\\000\\000\\000\\000\\000\\000\\001\\000\\$1\\000\\001\\000\\000\\000" > /dev/input/$EV
  printf '\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000' > /dev/input/$EV
  printf "\\000\\000\\000\\000\\000\\000\\000\\000\\001\\000\\$1\\000\\000\\000\\000\\000" > /dev/input/$EV
  printf '\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000' > /dev/input/$EV
}
case $N in 1) C=002;; 2) C=003;; 3) C=004;; 4) C=005;; 5) C=006;; 6) C=007;; 7) C=010;; 8) C=011;; 9) C=012;; *) exit 2;; esac
cd /APPS/hdhr/trials
echo "lv-$N-$LV-start" > /dev/kmsg
cat /dev/kmsg > raw.txt 2>/dev/null &
K=$!
sleep 1
echo "DebugLevel=$LV" > /proc/utopia_mdb/pq
sleep 1
key $C
sleep $T
echo "DebugLevel=OFF" > /proc/utopia_mdb/pq
sleep 1
kill $K 2>/dev/null
key 013
awk -v t="lv-$N-$LV-start" 'f{print} index($0,t){f=1}' raw.txt | sed "s/^[^;]*;//" > lv-$N-$LV.txt
rm -f raw.txt
echo "trial $N level $LV: $(grep -c "" lv-$N-$LV.txt) lines, picture-processing $(grep -c "\[PQ\]" lv-$N-$LV.txt)"
grep "\[PQ\]" lv-$N-$LV.txt | sed "s/0x[0-9a-fA-F]*/X/g" | awk '{k=$0; gsub(/[0-9]+/,"N",k); k=substr(k,1,100); if(!(k in c)) f[k]=substr($0,1,190); c[k]++} END{for(k in c) print c[k], f[k]}' | sort -rn | awk 'NR<=40'
