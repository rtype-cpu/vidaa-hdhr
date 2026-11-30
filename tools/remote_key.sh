#!/bin/sh
# Presses buttons on the TV's remote, by writing key events to the remote receiver's own input device
# ("MTK Smart TV IR Receiver"). Run on the TV as root. Because the press arrives where the real remote's
# does, the TV treats it the same way, including keeping a button for itself.
#
#   remote_key.sh [-w <tenths of a second between presses, default 4>] <button> [button ...]
#
# A button is a name from the list below, or a number: the Linux key code to send.
#   up down left right ok back home menu info subtitle
#   red green yellow blue   chup chdown   volup voldown mute
#   0 1 2 3 4 5 6 7 8 9     (the digit buttons; give a code above 9 as a number, e.g. 352)
# Some buttons have more than one candidate code (which one this TV's remote really sends is not known
# for all of them): "ok" sends 28 (Enter), "ok2" 352; "back" 158, "back2" 174 (Exit), "back3" 1 (Esc).
#
# Known to work: the power button (number 116) and volume up and down. The other names have not each
# been tried.
#
# Power is a toggle, and the TV answers on the network in standby too, so find out which way it is
# BEFORE pressing 116:
#   dmesg | grep "last_poweron_state\|MUTE_ACTION" | sed -n '$p'
# The newest line says "value: off" (or MUTE_ACTION_MUTE) in standby and "value: on" (or UNMUTE) when
# the screen is on.
# Do not use it while someone is watching: the TV cannot tell these presses from real ones.

EV=$(awk '/^N: Name=/{ir = ($0 ~ /IR Receiver/)} /^H: Handlers=/ && ir {for (i = 1; i <= NF; i++) if ($i ~ /^event[0-9]+$/) {print $i; exit}}' /proc/bus/input/devices)
[ -n "$EV" ] || { echo "the remote receiver's input device was not found"; exit 1; }
WAIT=4
[ "$1" = "-w" ] && { WAIT=$2; shift 2; }

code_of() {
  case "$1" in
    up) echo 103 ;; down) echo 108 ;; left) echo 105 ;; right) echo 106 ;;
    ok) echo 28 ;; ok2) echo 352 ;;
    back) echo 158 ;; back2) echo 174 ;; back3) echo 1 ;;
    home) echo 172 ;; menu) echo 139 ;; info) echo 358 ;; subtitle) echo 370 ;;
    red) echo 398 ;; green) echo 399 ;; yellow) echo 400 ;; blue) echo 401 ;;
    chup) echo 402 ;; chdown) echo 403 ;;
    volup) echo 115 ;; voldown) echo 114 ;; mute) echo 113 ;;
    0) echo 11 ;; 1) echo 2 ;; 2) echo 3 ;; 3) echo 4 ;; 4) echo 5 ;; 5) echo 6 ;; 6) echo 7 ;; 7) echo 8 ;; 8) echo 9 ;; 9) echo 10 ;;
    *[!0-9]*|"") echo "" ;;
    *) echo "$1" ;;
  esac
}

# One input event as this TV's 32-bit programs see it: 8 bytes of time (left zero), type, code, value.
event() {   # type code value
  lo=$(printf '%o' $(($2 & 255)))
  hi=$(printf '%o' $(($2 >> 8)))
  printf "\\000\\000\\000\\000\\000\\000\\000\\000\\$(printf '%o' $1)\\000\\$lo\\$hi\\$(printf '%o' $3)\\000\\000\\000" > /dev/input/$EV
}

for B in "$@"; do
  C=$(code_of "$B")
  [ -n "$C" ] || { echo "unknown button: $B"; exit 2; }
  event 1 "$C" 1      # key down
  event 0 0 0         # end of this report
  event 1 "$C" 0      # key up
  event 0 0 0
  echo "pressed $B (code $C)"
  i=0
  while [ $i -lt "$WAIT" ]; do usleep 100000 2>/dev/null || sleep 1; i=$((i + 1)); done
done
