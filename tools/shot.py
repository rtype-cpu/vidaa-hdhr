"""Takes pictures of one moment of Live TV at each stage, fetches them and saves them as PNG files:

    1-source      the frame as it came out of the decoder, before anything of ours (interlaced: both
                  fields woven together, so moving things show comb teeth here by nature)
    2-ours-N      the picture(s) our graphics helper handed to the TV: deinterlaced, enhanced, scaled
    3-tv-1080     what the TV's capture hardware returns at 1920x1080  (with --capture)
    4-tv-2160     the same at 3840x2160                                 (with --capture)

    python tools/shot.py <ssh key> [count 1..8] [output folder] [--capture] [--force]

--force signals a helper whose program file has since been replaced (only safe when that helper is
known to have the save switch).

Live TV must be playing in a direct mode (the helper must be running). Stages 1 and 2 come from the
helper's own save switch (SIGUSR1; src/tvgpu_helper.c) and are of the same frame. Stages 3 and 4 are
taken a moment later through the maker's capture interface (the TV project's video/capshot.c, installed
as /APPS/hdhr/capshot); they are of the video plane only, without menus or the volume bar.

Colour: the helper's output is turned into RGB with the HD matrix (BT.709, video range), which is what
the TV applies to a 1080-line picture; an SD source with the SD matrix (BT.601).
"""
import os
import re
import subprocess
import sys
import time

import numpy as np
from PIL import Image

args = [a for a in sys.argv[1:] if not a.startswith("--")]
capture = "--capture" in sys.argv
key = args[0]
count = int(args[1]) if len(args) > 1 else 1
out = args[2] if len(args) > 2 else "shots"
os.makedirs(out, exist_ok=True)
if not os.environ.get("TV_HOST"):
    sys.exit("set TV_HOST to the TV's address on your network (and TV_SSH_PORT if it is not 8009)")
ssh = ["ssh", "-i", key, "-p", os.environ.get("TV_SSH_PORT", "8009"), "-o", "ConnectTimeout=8", "root@" + os.environ["TV_HOST"]]
STATUS = "awk 'BEGIN{RS=\"[\\r\\n]\"} /tvgpu-helper: [0-9]/' /tmp/hdhr-direct.log | sed -n '$p'"


def run(cmd, binary=False):
    r = subprocess.run(ssh + [cmd], capture_output=True)
    return r.stdout if binary else r.stdout.decode(errors="replace")


def to_rgb(y, u, v, hd):
    """y, u, v: float arrays of the same shape, video range. Returns an 8-bit RGB array."""
    yy = (y - 16.0) * (255.0 / 219.0)
    u = (u - 128.0) * (255.0 / 224.0)
    v = (v - 128.0) * (255.0 / 224.0)
    if hd:
        r, g, b = yy + 1.5748 * v, yy - 0.1873 * u - 0.4681 * v, yy + 1.8556 * u
    else:
        r, g, b = yy + 1.402 * v, yy - 0.344136 * u - 0.714136 * v, yy + 1.772 * u
    return np.clip(np.stack([r, g, b], axis=2), 0, 255).astype(np.uint8)


def pgm(data):
    m = re.match(rb"P5\n(\d+) (\d+)\n255\n", data)
    w, h = int(m.group(1)), int(m.group(2))
    return np.frombuffer(data[m.end():m.end() + w * h], dtype=np.uint8).reshape(h, w).astype(np.float32)


stamp = time.strftime("%H%M%S")
before = run(STATUS).strip()
print("helper before:", before if before else "(no status line yet)")
ok = run("rm -f /tmp/tvgpu-shot-*; echo %d > /tmp/tvgpu-save; "
         "P=$(ps -eo pid,comm | awk '$2==\"tvgpu-helper\"{print $1}'); "
         # a helper started before the save switch existed would be ended by the signal: leave that one alone
         "[ -n \"$P\" ] && { %s ! ls -l /proc/$P/exe | grep -q deleted; } && kill -USR1 $P && echo asked" % (count, "true ||" if "--force" in sys.argv else ""))
if "asked" not in ok:
    print("the helper is not running, or is one from before the save switch: change channel in Live TV and try again")
    sys.exit(1)
time.sleep(2.5)
names = [n for n in run("ls /tmp/tvgpu-shot-* 2>/dev/null").split() if n]
if not names:
    print("no pictures were saved")
    sys.exit(1)
src = {}
for n in sorted(names):
    data = run("cat " + n, binary=True)
    m = re.search(r"-src-([yuv])-(\d+)-(\d+)x(\d+)\.pgm$", n)
    if m:
        src[(int(m.group(2)), m.group(1))] = pgm(data)
        continue
    m = re.search(r"-(\d+)-f(-?\d+)-(\d+)x(\d+)\.yuyv$", n)
    if not m:
        continue
    idx, field, w, h = int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4))
    if len(data) != w * h * 2:
        print("unexpected size for", n, len(data))
        continue
    a = np.frombuffer(data, dtype=np.uint8).reshape(h, w // 2, 4).astype(np.float32)
    y = np.empty((h, w), np.float32)
    y[:, 0::2] = a[:, :, 0]
    y[:, 1::2] = a[:, :, 2]
    name = os.path.join(out, "%s-2-ours-%d-f%d-%dx%d.png" % (stamp, idx, field, w, h))
    Image.fromarray(y.astype(np.uint8)).save(name[:-4] + "-y.png")       # exact brightness, for measuring
    Image.fromarray(to_rgb(y, np.repeat(a[:, :, 1], 2, axis=1), np.repeat(a[:, :, 3], 2, axis=1), True)).save(name)
    print("saved", name)
for k in sorted(set(i for i, _ in src)):
    if not all((k, c) in src for c in "yuv"):
        continue
    y = src[(k, "y")]
    h, w = y.shape
    u = np.repeat(np.repeat(src[(k, "u")], 2, axis=0), 2, axis=1)[:h, :w]
    v = np.repeat(np.repeat(src[(k, "v")], 2, axis=0), 2, axis=1)[:h, :w]
    name = os.path.join(out, "%s-1-source-%d-%dx%d.png" % (stamp, k, w, h))
    Image.fromarray(to_rgb(y, u, v, h > 576)).save(name)
    Image.fromarray(y.astype(np.uint8)).save(name[:-4] + "-y.png")       # exact brightness, for measuring
    print("saved", name)
run("rm -f /tmp/tvgpu-shot-* /tmp/tvgpu-save")
print("helper after: ", run(STATUS).strip())

if capture:
    for label, w, h in (("3-tv-1080", 1920, 1080), ("4-tv-2160", 3840, 2160)):
        text = run("LP=''; for E in /proc/[0-9]*/environ; do LP=$(awk 'BEGIN{RS=\"\\0\"} /^LD_LIBRARY_PATH=/{sub(/^LD_LIBRARY_PATH=/,\"\");print;exit}' $E 2>/dev/null); "
                   "[ -n \"$LP\" ] && break; done; export LD_LIBRARY_PATH=\"$LP\"; rm -f /tmp/cap.raw; "
                   "/APPS/hdhr/capshot 0 %d %d /tmp/cap.raw 2>&1 | grep 'result\\|saved'" % (w, h))
        results = " ".join(re.findall(r"(\w[\w ]*?): result (-?\d+)", text) and ["%s %s" % (a.strip().split()[-1], b) for a, b in re.findall(r"(\w[\w ]*?): result (-?\d+)", text)])
        data = run("cat /tmp/cap.raw 2>/dev/null; rm -f /tmp/cap.raw", binary=True)
        if len(data) != w * h * 4:
            print("capture at %dx%d did not give a picture (%d bytes); results: %s" % (w, h, len(data), results))
            continue
        a = np.frombuffer(data, dtype=np.uint8).reshape(h, w, 4)
        name = os.path.join(out, "%s-%s-%dx%d.png" % (stamp, label, w, h))
        Image.fromarray(np.ascontiguousarray(a[:, :, [2, 1, 0]])).save(name)
        print("saved", name, "| results:", results)
    print("helper after the captures:", run(STATUS).strip())
