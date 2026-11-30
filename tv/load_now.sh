#!/bin/sh
# Reports how busy the TV is over 10 seconds: all four cores together, the busiest programs, memory,
# temperature, and what Live TV's relay is doing.
A=$(awk 'NR==1{print $2+$3+$4+$7+$8, $5+$6}' /proc/stat)
for P in /proc/[0-9]*; do
  [ -r $P/stat ] && echo "${P#/proc/} $(awk '{print $14+$15}' $P/stat 2>/dev/null)"
done > /tmp/load_a.txt
sleep 10
B=$(awk 'NR==1{print $2+$3+$4+$7+$8, $5+$6}' /proc/stat)
echo "$A $B" | awk '{b=$3-$1; i=$4-$2; printf "whole TV over 10 s: %.2f of 4 cores busy (%.0f%%)\n", 4*b/(b+i), 100*b/(b+i)}'
echo "busiest programs (cores):"
for P in /proc/[0-9]*; do
  [ -r $P/stat ] && echo "${P#/proc/} $(awk '{print $14+$15}' $P/stat 2>/dev/null) $(awk '{print $2}' $P/stat 2>/dev/null)"
done | awk 'NR==FNR{a[$1]=$2; next} ($1 in a){d=($2-a[$1])/1000; if (d>=0.03) printf "  %.2f  %s\n", d, $3}' /tmp/load_a.txt - | sort -rn | sed -n 1,8p
rm -f /tmp/load_a.txt
awk '/MemAvailable/{printf "memory free: %.0f MB\n", $2/1024}' /proc/meminfo
for Z in /sys/class/thermal/thermal_zone*/temp; do [ -r $Z ] && awk -v z=$Z '{printf "temperature: %.0f C\n", $1/1000}' $Z; done | sed -n 1,2p
echo "cpu speed now: $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq 2>/dev/null) of $(cat /sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq 2>/dev/null) kHz"
ps -eo args | grep "[L]auncher-hdhrtv\|[f]fmpeg -nostdin" | awk '{print substr($0,1,60)}' | sort | awk '$0!=p{print "running: " $0; p=$0}'
