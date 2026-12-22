#!/bin/bash
# The guide service and the logos, against pretend ones: working, failing, and switched off.
#   native/try_guide.sh <letters.bin> <folder for the pictures>
cd "$(dirname "$0")"; mkdir -p "$2"; O=$(realpath "$2"); L=$(realpath "$1"); T=$(mktemp -d); bad=0
gcc -DHOST -DNO_RELAY -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Wno-unused-function -o $T/livetv livetv.c -lpthread || exit 1
cp "$L" $T/letters.bin; cp fake_fetch.py $T/fetch; sed -i 's/\r$//' $T/fetch; chmod +x $T/fetch
run() { # name port fetch script
    mkdir -p $T/$1; python3 fake_relay.py $2 $T/$1.asked & local R=$!; sleep .7
    printf "$4" | FETCH_LOG=$T/$1.fetched HDHR_PORT=$2 HDHR_FETCH=$3 $T/livetv $T $T/$1 > $T/$1.log 2>&1; echo "end $?" >> $T/$1.log; kill $R; }
LOOK='key down\nwait 2500\nshot %s-list.ppm\nkey up\nkey right\nwait 1200\nshot %s-guide.ppm\nkey back\nkey back\nkey blue\nwait 600\nshot %s-banner.ppm\n'
look() { printf "$LOOK" $O/$1 $O/$1 $O/$1 | sed 's/$/\\n/' | tr -d '\n'; }
mkdir -p $T/off; echo "guide 0" > $T/off/settings.txt
run works 18781 $T/fetch "wait 1000\n$(look works)end\n" &
run fails 18782 /bin/false "wait 1000\n$(look fails)end\n" &
run off 18783 $T/fetch "wait 1000\n$(look off)key right\nwait 200\nkey down\nkey down\nkey down\nkey down\nkey down\nkey down\nwait 100\nshot $O/off-settings.ppm\nkey ok\nwait 100\nshot $O/on-settings.ppm\nkey back\nkey down\nwait 2500\nshot $O/on-list.ppm\nend\n" &
wait
( sleep 0; mkdir -p $T/again; cp -r $T/works/* $T/again/; run again 18784 $T/fetch "wait 1000\n$(look again)end\n" )     # what is kept is used
is() { if eval "$2"; then echo "ok    $1"; else echo "FAIL  $1"; bad=1; fi; }
for n in works fails off again; do is "$n: ends cleanly" "tail -1 $T/$n.log | grep -qx 'end 0'"; done
is "works: the service was asked once" "[ \$(grep -c /api/guide $T/works.fetched) = 1 ]"
is "works: the key is encoded" "grep -q 'DeviceAuth=made%2Bup%2Fkey%3D' $T/works.fetched"
is "works: only the safe logo addresses" "! grep -q not-secure $T/works.fetched"
is "works: broadcast not asked for channel 1's guide" "! grep -qx /schedule/1 $T/works.asked"
is "works: a file that is no picture is thrown away" "[ \$(ls $T/works/logos | wc -l) = 1 ]"
is "fails: the broadcast's guide instead" "grep -qx /schedule/1 $T/fails.asked"
is "fails: the list filled from the broadcast" "grep -qx /nownext/4 $T/fails.asked"
is "off: nothing of the internet until switched on" "[ \$(grep -c /api/guide $T/off.fetched) = 1 ] && head -1 $T/off.fetched | grep -q /api/guide"
is "off: the setting is kept" "grep -qx 'guide 1' $T/off/settings.txt"
is "again: guide and logo from the folder" "! grep -q '/api/guide\|/1.png' $T/again.fetched 2>/dev/null"
[ $bad = 0 ] || tail -n 8 $T/*.log $T/*.fetched; rm -rf $T; exit $bad
