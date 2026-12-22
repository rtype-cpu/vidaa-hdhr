#!/bin/sh
# tvcheck.sh: does this TV look able to run Live TV HDHR (vidaa-hdhr)?
#
# The installer runs it for you. By hand, on the TV, as root, over SSH:      sh tvcheck.sh
# It only reads things; it changes nothing, starts nothing and shows nothing on the screen.
# It needs nothing beyond sh, cat, ls, grep, sed and awk.
#
# Each line starts with  ok    : the same as on the TV everything was built and tested on
#                        DIFF  : different; it may still work
#                        STOP  : the ready-built programs cannot work here as they are
# The last line gives the verdict.

stops=0
diffs=0
ok()   { echo "ok    $1"; }
diff_() { echo "DIFF  $1"; diffs=$((diffs + 1)); }
stop() { echo "STOP  $1"; stops=$((stops + 1)); }
info() { echo "      $1"; }

echo "Live TV HDHR compatibility check (reads only, shows nothing on screen)"
echo

if [ "$(id -u 2>/dev/null)" = "0" ] || [ -r /proc/1/environ ]; then ok "running as root"; else stop "not running as root: the programs need root"; fi

# ---- processor and kernel ------------------------------------------------------------------------
cores=$(grep -c "^processor" /proc/cpuinfo 2>/dev/null)
part=$(grep -m1 "CPU part" /proc/cpuinfo 2>/dev/null | sed 's/.*: *//')
if [ "$part" = "0xd09" ]; then ok "processor: $cores x Cortex-A73"
else diff_ "processor: $cores cores, ARM part ${part:-unknown} (test TV: 4 x Cortex-A73)"; fi
model=$(sed 's/\x00//g' /proc/device-tree/model 2>/dev/null)
case "$model" in
  *MT5896*|*MT9655*|*mt5896*|*mt9655*) ok "chip: $model" ;;
  "") diff_ "chip: the TV does not say (test TV: MediaTek MT5896, sold as MT9655)" ;;
  *) diff_ "chip: $model (test TV: MediaTek MT5896, sold as MT9655). Live TV HDHR depends on this chip family's video decoder and display interface" ;;
esac
if grep -q aarch64 /proc/version 2>/dev/null || [ -e /lib/ld-linux-aarch64.so.1 ] || [ -d /sys/kernel/debug ] && grep -q "CPU architecture: 8" /proc/cpuinfo 2>/dev/null; then
  ok "64-bit kernel (the converter is a 64-bit program; it is tried for real after copying)"
else
  stop "this does not look like a 64-bit ARM kernel: the ready-built converter is a 64-bit program"
fi
if [ -e /lib/ld-linux-armhf.so.3 ]; then ok "32-bit ARM hard-float programs can start here (the relay and the graphics helper)"
else stop "no /lib/ld-linux-armhf.so.3: the relay and the graphics helper are 32-bit hard-float programs"; fi

# ---- the TV's own libraries ----------------------------------------------------------------------
pid=$(grep -l "^SystemUI" /proc/[0-9]*/comm 2>/dev/null | awk 'NR==1' | sed 's#/proc/##; s#/comm##')
path=""
[ -n "$pid" ] && path=$(sed 's/\x00/\n/g' /proc/$pid/environ 2>/dev/null | grep '^LD_LIBRARY_PATH=' | sed 's/^[^=]*=//')
if [ -n "$path" ]; then ok "library path taken from the TV's own interface program (SystemUI)"
else stop "no running SystemUI program to take the library path from: the relay starts the helper with that path"; fi
dirs=$(echo "$path:/lib:/usr/lib:/vendor/lib:/basic/lib:/system/lib" | sed 's/:/ /g')
find_lib() {
  for d in $dirs; do [ -e "$d/$1" ] && { echo "$d/$1"; return; }; done
}
f=$(find_lib libdirectfb-1.4.so.0)
if [ -n "$f" ]; then ok "graphics system: DirectFB 1.4 ($f)"; else stop "libdirectfb-1.4.so.0 not found: the helper joins the TV's graphics system through it"; fi
f=$(find_lib libmali.so)
if [ -n "$f" ]; then ok "graphics chip driver: $f"; else stop "libmali.so not found: deinterlacing and scaling run on a Mali graphics chip"; fi
f=$(find_lib libasound.so.2)
if [ -n "$f" ]; then ok "sound: ALSA ($f)"; else stop "libasound.so.2 not found: the helper plays the sound through ALSA"; fi
f=$(find_lib libmi.so)
if [ -n "$f" ]; then
  missing=""
  for s in MI_DISP_GetHandle MI_DISP_ConnectInput MI_DISP_Flip MI_DISP_ApplySetting MI_DISP_SetMute MI_OS_AllocateIommuMemory MI_OS_Pa2NonCachedVa; do
    grep -q "$s" "$f" 2>/dev/null || missing="$missing $s"
  done
  if [ -z "$missing" ]; then ok "display interface: $f has the calls the helper uses"
  else stop "display interface: $f lacks$missing: pictures cannot be put on the video plane the way the helper does it"; fi
else
  stop "libmi.so not found: this is the maker's interface the helper shows pictures through"
fi

# ---- hardware decoder ----------------------------------------------------------------------------
if [ -e /dev/video1 ]; then
  name=$(cat /sys/class/video4linux/video1/name 2>/dev/null)
  case "$name" in
    *vcodec*dec*|*vdec*) ok "hardware decoder: /dev/video1 ($name)" ;;
    "") diff_ "hardware decoder: /dev/video1 is there but does not say what it is" ;;
    *) diff_ "hardware decoder: /dev/video1 calls itself \"$name\" (test TV: a MediaTek video decoder)" ;;
  esac
else
  stop "no /dev/video1: the hardware video decoder is not where the helper looks for it"
fi
for h in mtk_vdec_es mtk_vdec_fb mtk_shm_buf_vdec; do
  if [ -e /dev/dma_heap/$h ]; then ok "decoder memory pool: /dev/dma_heap/$h"
  else stop "no /dev/dma_heap/$h: the decoder's buffers are taken from it"; fi
done
[ -e /proc/utopia_mdb/pq ] && ok "picture controls: /proc/utopia_mdb/pq" || diff_ "no /proc/utopia_mdb/pq: the picture switches in the menu will do nothing"

# ---- where things go -----------------------------------------------------------------------------
if [ -d /APPS ] && [ -w /APPS ]; then ok "/APPS is there and writable (programs only run from under it)"
else stop "/APPS is missing or not writable"; fi
if [ -d /var/local ] && [ -w /var/local ]; then ok "/var/local is there and writable (the tile's page goes here)"
else stop "/var/local is missing or not writable"; fi
# (this TV has no `df`: the free blocks are read from the file system's own table, 4 KB each)
dev=$(awk '$2 == "/APPS" {print $1}' /proc/mounts 2>/dev/null | sed 's#.*/##')
free=""
[ -n "$dev" ] && [ -r /proc/fs/ext4/$dev/mb_groups ] && free=$(awk 'NR > 1 {s += $3} END {printf "%d", s * 4 / 1024}' /proc/fs/ext4/$dev/mb_groups 2>/dev/null)
if [ -n "$free" ]; then
  if [ "$free" -ge 30 ] 2>/dev/null; then ok "Storage: /APPS, $free MB free (about 10 MB needed)"
  else stop "Storage: /APPS, $free MB free: about 10 MB is needed"; fi
else info "Storage: free space under /APPS could not be read (about 10 MB is needed)"; fi
if [ -e /APPS/websdk/Appinfo.json ]; then ok "Home screen's tile list: /APPS/websdk/Appinfo.json"
else diff_ "no /APPS/websdk/Appinfo.json: a Home tile cannot be added the way the installer does it"; fi
mode=$(getenforce 2>/dev/null)
[ -n "$mode" ] && info "SELinux: $mode (the test TV: Enforcing; it is left as it is)"

# ---- what is already there -----------------------------------------------------------------------
[ -e /APPS/hdhr/hdhr-relay ] && info "Live TV HDHR is already on this TV (/APPS/hdhr): installing again updates it"
running=""
for p in /proc/[0-9]*; do
  c=$(cat $p/comm 2>/dev/null)
  case "$c" in hdhr-relay|Launcher-hdhrtv|tvgpu-helper) running="$running $c" ;; esac
done
[ -n "$running" ] && echo "BUSY  Live TV HDHR is running now ($running ): close it on the TV before installing"

echo
if [ "$stops" -gt 0 ]; then echo "VERDICT: $stops thing(s) stop Live TV HDHR from working on this TV as built."
elif [ "$diffs" -gt 0 ]; then echo "VERDICT: what Live TV HDHR needs is here, with $diffs difference(s) from the test TV."
else echo "VERDICT: what Live TV HDHR needs is here, the same as on the test TV."; fi
