#!/bin/bash
# Leaving, with the real relay: the app must end by itself (its last word is "left"; setsid -w hides a kill), and nothing of ours may be left running.
#   native/try_leave.sh <letters.bin>
cd "$(dirname "$0")"; T=$(mktemp -d); trap 'rm -rf $T' EXIT; bad=0
mkdir -p $T/bin $T/data; cp "$1" $T/letters.bin
gcc -DHOST -g -O1 -Wall -Wno-unused-function -o $T/livetv livetv.c -lpthread || exit 1
gcc -O1 -w -I../relay -o $T/bin/hdhr-relay ../relay/*.c || exit 1
export HDHR_PORT=18778
ask() { [ "$1" = "$2" ] && echo "ok    $3" || { echo "FAIL  $3 (got $1)"; bad=1; }; }
left() { pgrep -f "$T/bin/hdhr-relay|hdhr-relay auto $HDHR_PORT" | wc -l; }
run() { printf "$1" | setsid -w $T/livetv $T $T/data > $T/log 2>&1; }
run 'wait 1500\nend\n'; ask "$(tail -1 $T/log | cut -d' ' -f2)" left "leaving ends the app normally"
grep -q "relay started" $T/log; ask $? 0 "the relay had been started"
run 'wait 2500\nend\n'; ask "$(tail -1 $T/log | cut -d' ' -f2)" left "opened again at once, and left"
sleep 1; ask "$(left)" 0 "no relay left behind"
(sleep 4 | setsid -w $T/livetv $T $T/data > $T/log 2>&1) & sleep 1.5
ask "$(left)" 1 "one relay while it runs"
pkill -KILL -f "^$T/livetv"; sleep 3; ask "$(left)" 0 "killed outright: the relay leaves too"
exit $bad
