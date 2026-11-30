"""Tries picture enhancements on the PC, on real frames recorded from the TV (tools/rec.py's
"...-frames.npz"), to see whether any is worth building into the graphics helper.

    python tools/enhance_try.py <frames.npz> <frame number> <output png> [x0,y0,x1,y1 ...]

Each crop box (in source points; three are chosen if none is given) becomes a row; the columns are

  1 as now        deinterlaced, scaled to 1920x1080 with the bicubic the helper uses
  2 sharper       Lanczos scaling, then a moderate unsharp mask
  3 cleaned       an edge-keeping smoothing at source size first (takes out blocking and ringing), then 2
  4 over time     the same place in the two frames either side averaged in where it has not changed
                  (steadies noise and compression shimmer), then 3 with stronger sharpening
  5 limited       as 4, but the sharpening is held inside the local range, so edges cannot grow halos

Only brightness is processed differently; colour is scaled the same way in every column.
Everything here is plain arithmetic the graphics chip could also do. It cannot invent detail that the
broadcast has thrown away.
"""
import os
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import deint_model as dm

d = np.load(sys.argv[1])
k = int(sys.argv[2])
out_name = sys.argv[3]
boxes = [tuple(int(v) for v in a.split(",")) for a in sys.argv[4:]]
Y, U, V = d["y"], d["u"], d["v"]
n, h, w = Y.shape
k = max(2, min(n - 3, k))
TUNED = dict(dm.CANDIDATE, c0=0.002, c1=0.008, a0=0.002, a1=0.006)


def one_moment(cur, prev):
    """Whole-frame guess: are this frame's two fields one moment? (as tools/rec.py's cadence)"""
    ys = np.arange(3, h - 3, 2) | 1
    now, old, a, b = cur[ys], prev[ys], cur[ys - 1], cur[ys + 1]
    sel = np.abs(now - old) > 4 / 255
    if sel.sum() < now.size / 100:
        return True
    st = lambda y: np.maximum(np.minimum(a, b) - y, y - np.maximum(a, b)).clip(0)
    return st(now)[sel].sum() / max(st(old)[sel].sum(), 1e-6) < 0.45


def progressive(i):
    """Frame i as a whole picture, brightness 0..1: as it is if its fields are one moment, else deinterlaced."""
    cur, prev = Y[i].astype(np.float32) / 255, Y[i - 1].astype(np.float32) / 255
    if one_moment(cur, prev):
        return cur
    return dm.deinterlace(cur, prev, 0, "candidate", TUNED)[0]


def bilateral(a, radius=2, sigma_s=1.5, sigma_r=6.0 / 255):
    acc = np.zeros_like(a)
    wsum = np.zeros_like(a)
    for dy in range(-radius, radius + 1):
        for dx in range(-radius, radius + 1):
            b = dm.shift(a, dy, dx)
            wgt = np.exp(-(dy * dy + dx * dx) / (2 * sigma_s ** 2)) * np.exp(-((b - a) ** 2) / (2 * sigma_r ** 2))
            acc += b * wgt
            wsum += wgt
    return acc / wsum


def over_time(i, span=2, sigma=5.0 / 255):
    base = progressive(i)
    acc, wsum = base.copy(), np.ones_like(base)
    for j in range(i - span, i + span + 1):
        if j == i or j < 1 or j >= n:
            continue
        other = progressive(j)
        diff = dm.box(np.abs(other - base), 1, 1)   # the neighbourhood must agree, not just the point
        wgt = np.exp(-(diff ** 2) / (2 * sigma ** 2))
        acc += other * wgt
        wsum += wgt
    return acc / wsum


def to_img(a):
    return Image.fromarray((np.clip(a, 0, 1) * 255 + 0.5).astype(np.uint8))


def scale(a, how):
    return np.asarray(to_img(a).resize((1920, 1080), how), dtype=np.float32) / 255


def unsharp(a, radius, amount):
    blur = np.asarray(to_img(a).filter(ImageFilter.GaussianBlur(radius)), dtype=np.float32) / 255
    return a + amount * (a - blur)


def limited_sharpen(a, radius, amount):
    """Unsharp, but the result may not leave the range of the 5x5 neighbourhood it started in."""
    sharp = unsharp(a, radius, amount)
    lo, hi = a.copy(), a.copy()
    for dy in (-2, 0, 2):
        for dx in (-2, 0, 2):
            b = dm.shift(a, dy, dx)
            lo, hi = np.minimum(lo, b), np.maximum(hi, b)
    return np.clip(sharp, lo, hi)


base = progressive(k)
clean = bilateral(base)
timed = bilateral(over_time(k))
variants = [
    ("1 as now", scale(base, Image.BICUBIC)),
    ("2 sharper", unsharp(scale(base, Image.LANCZOS), 1.6, 0.8)),
    ("3 cleaned", unsharp(scale(clean, Image.LANCZOS), 1.6, 0.8)),
    ("4 over time", unsharp(scale(timed, Image.LANCZOS), 1.6, 1.3)),
    ("5 limited", limited_sharpen(scale(timed, Image.LANCZOS), 1.6, 1.6)),
]
# colour, the same for all
u = np.asarray(Image.fromarray(U[k]).resize((1920, 1080), Image.BICUBIC), dtype=np.float32)
v = np.asarray(Image.fromarray(V[k]).resize((1920, 1080), Image.BICUBIC), dtype=np.float32)


def rgb(y):
    yy = (y * 255 - 16.0) * (255.0 / 219.0)
    uu, vv = (u - 128.0) * (255.0 / 224.0), (v - 128.0) * (255.0 / 224.0)
    return np.clip(np.stack([yy + 1.402 * vv, yy - 0.344136 * uu - 0.714136 * vv, yy + 1.772 * uu], 2), 0, 255).astype(np.uint8)


if not boxes:
    boxes = [(w // 2 - 90, h // 2 - 110, w // 2 + 90, h // 2 + 10), (60, 60, 240, 180), (w - 260, h - 200, w - 80, h - 80)]
sx, sy = 1920 / w, 1080 / h
cw, ch = 384, 288
sheet = Image.new("RGB", (cw * len(variants), (ch + 18) * len(boxes)), "black")
draw = ImageDraw.Draw(sheet)
for r, (x0, y0, x1, y1) in enumerate(boxes):
    for c, (name, y) in enumerate(variants):
        crop = Image.fromarray(rgb(y)).crop((int(x0 * sx), int(y0 * sy), int(x1 * sx), int(y1 * sy))).resize((cw, ch), Image.LANCZOS)
        sheet.paste(crop, (c * cw, r * (ch + 18) + 18))
        draw.text((c * cw + 4, r * (ch + 18) + 3), name, fill=(255, 255, 0))
sheet.save(out_name)
print("saved", out_name, sheet.size)
for name, y in variants:
    Image.fromarray(rgb(y)).save(out_name[:-4] + "-" + name.split()[0] + ".png")
print("full pictures saved beside it, one for each column")
