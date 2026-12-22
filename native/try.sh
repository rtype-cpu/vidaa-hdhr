#!/bin/bash
# Runs the native app on a Linux PC (or WSL) against fake_relay.py, presses buttons and saves every screen.
#   native/try.sh <letters.bin> <folder for the pictures>
set -e
cd "$(dirname "$0")"; L=$(realpath "$1"); mkdir -p "$2"; O=$(realpath "$2"); T=$(mktemp -d); trap 'kill $R 2>/dev/null; rm -rf $T' EXIT
gcc -DHOST -DNO_RELAY -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Wno-unused-function -o $T/livetv livetv.c -lpthread
cp "$L" $T/letters.bin; mkdir $T/data
python3 fake_relay.py 18777 $T/asked.log & R=$!
sleep 0.7
export HDHR_PORT=18777 HDHR_FETCH=/bin/false    # no internet: everything from the broadcast
$T/livetv $T $T/data > $T/one.log 2>&1 <<S
wait 100
shot $O/01-start.ppm
wait 1200
shot $O/02-banner.ppm
wait 2500
shot $O/03-now-next.ppm
key blue
wait 500
shot $O/04-signal.ppm
key down
wait 5000
shot $O/05-list.ppm
key yellow
key down
key yellow
key green
wait 100
shot $O/06-favourites.ppm
key green
key green
key green
key green
key down
key right
wait 500
key down
wait 100
shot $O/07-guide.ppm
key back
key back
key right
wait 500
key down
key down
key down
key down
key ok
key down
key ok
key down
key ok
wait 500
shot $O/08-settings.ppm
key back
wait 1500
shot $O/09-subtitles.ppm
key red
wait 100
shot $O/10-help.ppm
key ok
key 5
wait 100
shot $O/11-number.ppm
key ok
wait 700
shot $O/12-refused.ppm
key 6
key ok
wait 6000
shot $O/13-ends.ppm
key 7
key ok
wait 7000
shot $O/14-43.ppm
key left
wait 300
key 2
key 0
key 0
key ok
wait 700
shot $O/15-radio.ppm
key 9
key 9
key ok
wait 100
shot $O/16-none.ppm
key chup
wait 1000
key 1
key ok
wait 400
end
S
echo "app exit $?"; cat $T/one.log; echo "--- asked"; grep -v "^/mp/state" $T/asked.log; echo "--- kept"; cat $T/data/settings.txt
