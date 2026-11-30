"""Fetches the last few seconds the graphics helper has kept (the decoded frames, exactly as decoded) and
lays them out for looking at and measuring.

    python tools/rec.py <ssh key> [output folder] [--force]

Live TV must be playing an SD channel in a direct mode with hardware decoding. Nothing on the TV is
disturbed: the helper already holds the frames in memory and only writes them to a file when asked
(SIGUSR2; src/tvgpu_helper.c). The frames are the six seconds BEFORE the request, with none missing.

Written to the output folder, all starting with the time of the request:
  ...-sheet.png          every fifth frame as a small picture, oldest first, numbered, to find a shot
  ...-frame-NNN-y.png    every frame's brightness at full size (both fields woven, as decoded)
  ...-cadence.txt        for every frame, how its two fields relate, in the main picture and in a strip
                         along the bottom: "one moment" (25-a-second material), "two moments" (interlaced)
                         or "still"
--force signals a helper whose program file has since been replaced.
"""
import os
import struct
import subprocess
import sys
import time

import numpy as np
from PIL import Image, ImageDraw

args = [a for a in sys.argv[1:] if not a.startswith("--")]
key = args[0]
out = args[1] if len(args) > 1 else "shots/rec"
os.makedirs(out, exist_ok=True)
if not os.environ.get("TV_HOST"):
    sys.exit("set TV_HOST to the TV's address on your network (and TV_SSH_PORT if it is not 8009)")
ssh = ["ssh", "-i", key, "-p", os.environ.get("TV_SSH_PORT", "8009"), "-o", "ConnectTimeout=8", "root@" + os.environ["TV_HOST"]]


def run(cmd, binary=False):
    r = subprocess.run(ssh + [cmd], capture_output=True)
    return r.stdout if binary else r.stdout.decode(errors="replace")


stamp = time.strftime("%H%M%S")
ok = run("rm -f /tmp/tvgpu-rec.bin; P=$(ps -eo pid,comm | awk '$2==\"tvgpu-helper\"{print $1}'); "
         "[ -n \"$P\" ] && { %s ! ls -l /proc/$P/exe | grep -q deleted; } && kill -USR2 $P && echo asked"
         % ("true ||" if "--force" in sys.argv else ""))
if "asked" not in ok:
    print("the helper is not running, or is one from before the recorder: change channel in Live TV and try again")
    sys.exit(1)
for _ in range(20):
    time.sleep(0.5)
    if "yes" in run("[ -f /tmp/tvgpu-rec.bin ] && echo yes"):
        break
else:
    print("nothing was written: the recorder only runs for SD channels decoded in hardware")
    sys.exit(1)
data = run("cat /tmp/tvgpu-rec.bin; rm -f /tmp/tvgpu-rec.bin", binary=True)
end = data.index(b"\n")
tag, w, h, row, coffset, fsize, count = data[:end].split()
w, h, row, coffset, fsize, count = int(w), int(h), int(row), int(coffset), int(fsize), int(count)
print("%d frames of %dx%d fetched (%.1f MB)" % (count, w, h, len(data) / 1e6))
pos = end + 1
nbx = row // 16


def untile(buf):
    """The decoder's block layout to plain planes: brightness (h x w) and U, V (h/2 x w/2)."""
    rows32 = (h + 31) // 32
    y = np.frombuffer(buf, np.uint8, rows32 * nbx * 512).reshape(rows32, nbx, 32, 16).transpose(0, 2, 1, 3).reshape(rows32 * 32, nbx * 16)
    rows16 = (h // 2 + 15) // 16
    c = np.frombuffer(buf, np.uint8, rows16 * nbx * 256, coffset).reshape(rows16, nbx, 16, 16).transpose(0, 2, 1, 3).reshape(rows16 * 16, nbx * 16)
    return y[:h, :w], c[:h // 2, 0:w:2], c[:h // 2, 1:w:2]


def rgb(y, u, v):
    yy = (y.astype(np.float32) - 16.0) * (255.0 / 219.0)
    u = (np.repeat(np.repeat(u, 2, 0), 2, 1).astype(np.float32) - 128.0) * (255.0 / 224.0)
    v = (np.repeat(np.repeat(v, 2, 0), 2, 1).astype(np.float32) - 128.0) * (255.0 / 224.0)
    return np.clip(np.stack([yy + 1.402 * v, yy - 0.344136 * u - 0.714136 * v, yy + 1.772 * u], 2), 0, 255).astype(np.uint8)


frames = []
for i in range(count):
    pts, field = struct.unpack_from("<qi", data, pos)
    y, u, v = untile(data[pos + 12:pos + 12 + fsize])
    frames.append((pts, field, y.copy(), u.copy(), v.copy()))
    pos += 12 + fsize
last = frames[-1][0]

# every frame's brightness, and the sheet
tw, th = 240, 135
shown = list(range(0, count, 5))
cols = 6
sheet = Image.new("RGB", (cols * tw, ((len(shown) + cols - 1) // cols) * th), "black")
for n, i in enumerate(shown):
    pts, field, y, u, v = frames[i]
    t = Image.fromarray(rgb(y, u, v)).resize((tw, th), Image.BILINEAR)
    d = ImageDraw.Draw(t)
    d.rectangle((0, 0, 92, 12), fill=(0, 0, 0))
    d.text((2, 1), "%d  %.1fs ago" % (i, (last - pts) / 1e6), fill=(255, 255, 0))
    sheet.paste(t, ((n % cols) * tw, (n // cols) * th))
for i, (pts, field, y, u, v) in enumerate(frames):
    Image.fromarray(y).save(os.path.join(out, "%s-frame-%03d-y.png" % (stamp, i)))
name = os.path.join(out, stamp + "-sheet.png")
sheet.save(name)
print("saved", name)
# everything, with colour, in one file for experiments on the PC (tools/enhance_try.py)
name = os.path.join(out, stamp + "-frames.npz")
np.savez_compressed(name, y=np.stack([f[2] for f in frames]), u=np.stack([f[3] for f in frames]), v=np.stack([f[4] for f in frames]),
                    pts=np.array([f[0] for f in frames]), field=np.array([f[1] for f in frames]))
print("saved", name)


def stick(y, a, b):
    return np.maximum(np.minimum(a, b) - y, y - np.maximum(a, b)).clip(0)


def relation(cur, prev, r0, r1, c0, c1):
    """How a frame's two fields relate in a region: compares bottom-field lines against the top-field
    lines around them, with this frame's values and with the previous frame's."""
    cur, prev = cur[r0:r1, c0:c1].astype(np.float32), prev[r0:r1, c0:c1].astype(np.float32)
    ys = np.arange(3, cur.shape[0] - 3, 2) | 1
    now, old, a, b = cur[ys], prev[ys], cur[ys - 1], cur[ys + 1]
    sel = np.abs(now - old) > 4
    if sel.sum() < now.size / 100:
        return "still", 0.0
    ratio = float(stick(now, a, b)[sel].sum() / max(stick(old, a, b)[sel].sum(), 1e-6))
    return ("one moment" if ratio < 0.45 else "two moments" if ratio > 0.7 else "unclear"), ratio


lines = []
tally = {}
for i in range(1, count):
    pts, field, y = frames[i][0], frames[i][1], frames[i][2]
    step = (pts - frames[i - 1][0]) / 1000.0
    main = relation(y, frames[i - 1][2], 20, h - 60, w // 4, w - 10)
    strip = relation(y, frames[i - 1][2], h - 40, h - 4, w // 4, w - 10)
    tally[main[0]] = tally.get(main[0], 0) + 1
    lines.append("frame %3d  %5.2fs ago  step %3.0f ms  field order %2d  main picture: %-11s (%.2f)  bottom strip: %-11s (%.2f)"
                 % (i, (last - pts) / 1e6, step, field, main[0], main[1], strip[0], strip[1]))
name = os.path.join(out, stamp + "-cadence.txt")
open(name, "w").write("\n".join(lines) + "\n")
print("saved", name)
print("main picture over these frames:", ", ".join("%s %d" % kv for kv in sorted(tally.items())))
steps = [round((frames[i][0] - frames[i - 1][0]) / 1000.0) for i in range(1, count)]
odd = [(i, s) for i, s in enumerate(steps, 1) if s != 40]
print("frame times: %d steps of 40 ms%s" % (len(steps) - len(odd), "" if not odd else "; others: " + ", ".join("frame %d: %d ms" % o for o in odd[:8])))
