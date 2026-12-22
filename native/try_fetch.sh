#!/bin/bash
# The real downloader against the real picture server and servers it must refuse (needs the internet).
#   native/try_fetch.sh <address of a logo>
cd "$(dirname "$0")"; T=$(mktemp -d); trap 'rm -rf $T' EXIT; gcc -Wall -Wextra -o $T/f fetch.c -ldl || exit 1
is() { [ "$2" = "$3" ] && echo "ok    $1" || { echo "FAIL  $1 ($2)"; bad=1; }; }; bad=0
is "a logo comes" "$(echo "$1 $T/a" | $T/f cacert.pem 2>/dev/null)$(head -c4 $T/a | tail -c3)" 1PNG
is "expired certificate refused" "$(echo "https://expired.badssl.com/ $T/b" | $T/f cacert.pem 2>$T/e)" 0; cat $T/e
is "wrong host refused" "$(echo "https://wrong.host.badssl.com/ $T/b" | $T/f cacert.pem 2>/dev/null)" 0
is "http refused" "$(echo "http://example.com/ $T/b" | $T/f cacert.pem 2>/dev/null)" 0
is "missing file: 0, and the next still comes" "$(printf "${1%/*}/nothing-here.png $T/b\n$1 $T/c\n" | $T/f cacert.pem 2>/dev/null | tr -d '\n')" 01
is "nothing half-fetched is left" "$(ls $T | tr -d '\n')" acef
exit $bad
