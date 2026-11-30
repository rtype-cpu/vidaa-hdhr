"""Tries treatments for animation on the PC, on real frames recorded from the TV (tools/rec.py's
"...-frames.npz"), beside what the TV does now, to compare before anything is built into the helper.

    python tools/cartoon_try.py <frames.npz> <frame number> <output folder> [x0,y0,x1,y1 ...]

Saved in the output folder, named by the frame: one full 1920x1080 picture for each column, and a sheet
of close-ups (each crop box a row; three are chosen if none is given). The columns:

  A now, effect off    what the TV shows: every frame deinterlaced as if it were two moments, bicubic
  B now, effect on     A with the SD picture effect (Green): steadied over time, cleaned, sharpened
  C whole frames       the frame as broadcast, both fields together (animation is whole frames), bicubic
  D C cleaned          C with compression blocks and ringing smoothed away, sharper scaling, no sharpening
  E D lightly sharp    D with a little sharpening that cannot overshoot an edge
  F E colour edges     E with the colour rebuilt along the edges of the brightness (broadcast colour has
                       half the detail each way, which shows as soft or fringed colour on flat artwork)

Nothing is steadied over time in C to F: animation holds a drawing and then jumps, and averaging
across the jump leaves ghosts. Everything is plain arithmetic the graphics chip could also do.
Not for a release: a checking tool.
"""
import os
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import deint_model as dm

d = np.load(sys.argv[1])
k = int(sys.argv[2])
out_dir = sys.argv[3]
boxes = [tuple(int(v) for v in a.split(",")) for a in sys.argv[4:]]
Y, U, V = d["y"], d["u"], d["v"]
n, h, w = Y.shape
k = max(3, min(n - 3, k))
TUNED = dict(dm.CANDIDATE, c0=0.002, c1=0.008, a0=0.002, a1=0.006)
os.makedirs(out_dir, exist_ok=True)


def lum(i):
    return Y[i].astype(np.float32) / 255


def deinterlaced(i):
    """As the TV does now: the frame taken for two moments, the missing lines rebuilt where it moves."""
    return dm.deinterlace(lum(i), lum(i - 1), 0, "candidate", TUNED)[0]


def bilateral(a, radius, sigma_s, sigma_r, guide=None):
    g = a if guide is None else guide
    acc = np.zeros_like(a)
    wsum = np.zeros_like(a)
    for dy in range(-radius, radius + 1):
        for dx in range(-radius, radius + 1):
            wgt = np.exp(-(dy * dy + dx * dx) / (2 * sigma_s ** 2)) * np.exp(-((dm.shift(g, dy, dx) - g) ** 2) / (2 * sigma_r ** 2))
            acc += dm.shift(a, dy, dx) * wgt
            wsum += wgt
    return acc / wsum


def over_time(i, span=2, sigma=5.0 / 255):
    base = deinterlaced(i)
    acc, wsum = base.copy(), np.ones_like(base)
    for j in range(i - span, i + span + 1):
        if j == i or j < 1 or j >= n:
            continue
        other = deinterlaced(j)
        diff = dm.box(np.abs(other - base), 1, 1)
        wgt = np.exp(-(diff ** 2) / (2 * sigma ** 2))
        acc += other * wgt
        wsum += wgt
    return acc / wsum


def to_img(a):
    return Image.fromarray((np.clip(a, 0, 1) * 255 + 0.5).astype(np.uint8))


def scale(a, how):
    return np.asarray(to_img(a).resize((1920, 1080), how), dtype=np.float32) / 255


def limited_sharpen(a, radius, amount):
    blur = np.asarray(to_img(a).filter(ImageFilter.GaussianBlur(radius)), dtype=np.float32) / 255
    sharp = a + amount * (a - blur)
    lo, hi = a.copy(), a.copy()
    for dy in (-2, 0, 2):
        for dx in (-2, 0, 2):
            b = dm.shift(a, dy, dx)
            lo, hi = np.minimum(lo, b), np.maximum(hi, b)
    return np.clip(sharp, lo, hi)


def colour(plane, guide=None):
    """A colour plane (half size each way) at 1920x1080. With a guide (the cleaned brightness at source
    size), it is first brought to source size and then averaged only among neighbours whose brightness
    is alike, which pulls each colour edge onto the brightness edge it belongs to."""
    if guide is None:
        return np.asarray(Image.fromarray(plane).resize((1920, 1080), Image.BICUBIC), dtype=np.float32)
    full = np.asarray(Image.fromarray(plane).resize((w, h), Image.BILINEAR), dtype=np.float32) / 255
    full = bilateral(full, 3, 2.0, 7.0 / 255, guide)
    return np.asarray(to_img(full).resize((1920, 1080), Image.BICUBIC), dtype=np.float32)


def rgb(y, u, v):
    yy = (y * 255 - 16.0) * (255.0 / 219.0)
    uu, vv = (u - 128.0) * (255.0 / 224.0), (v - 128.0) * (255.0 / 224.0)
    return np.clip(np.stack([yy + 1.402 * vv, yy - 0.344136 * uu - 0.714136 * vv, yy + 1.772 * uu], 2), 0, 255).astype(np.uint8)


now = deinterlaced(k)
whole = lum(k)
clean = bilateral(whole, 3, 1.8, 7.0 / 255)
u0, v0 = colour(U[k]), colour(V[k])
d_pic = scale(clean, Image.LANCZOS)
e_pic = limited_sharpen(d_pic, 1.4, 0.7)
variants = [
    ("A now, effect off", scale(now, Image.BICUBIC), u0, v0),
    ("B now, effect on", limited_sharpen(scale(bilateral(over_time(k), 2, 1.5, 6.0 / 255), Image.LANCZOS), 1.6, 1.6), u0, v0),
    ("C whole frames", scale(whole, Image.BICUBIC), u0, v0),
    ("D C cleaned", d_pic, u0, v0),
    ("E D lightly sharp", e_pic, u0, v0),
    ("F E colour edges", e_pic, colour(U[k], clean), colour(V[k], clean)),
]
pictures = [(name, Image.fromarray(rgb(y, u, v))) for name, y, u, v in variants]
stem = os.path.join(out_dir, "frame%03d" % k)
for name, img in pictures:
    img.save("%s-%s.png" % (stem, name.replace(",", "").replace(" ", "-")))

if not boxes:
    boxes = [(w // 2 - 100, h // 2 - 120, w // 2 + 80, h // 2 + 15), (70, 70, 250, 205), (w - 270, h - 230, w - 90, h - 95)]
sx, sy = 1920 / w, 1080 / h
cw, ch = 480, 360
sheet = Image.new("RGB", (cw * len(pictures), (ch + 20) * len(boxes)), "black")
draw = ImageDraw.Draw(sheet)
for r, (x0, y0, x1, y1) in enumerate(boxes):
    for c, (name, img) in enumerate(pictures):
        crop = img.crop((int(x0 * sx), int(y0 * sy), int(x1 * sx), int(y1 * sy))).resize((cw, ch), Image.LANCZOS)
        sheet.paste(crop, (c * cw, r * (ch + 20) + 20))
        draw.text((c * cw + 5, r * (ch + 20) + 4), name, fill=(255, 255, 0))
sheet.save(stem + "-closeups.png")
print("saved", stem + "-closeups.png", sheet.size, "and", len(pictures), "full pictures")
