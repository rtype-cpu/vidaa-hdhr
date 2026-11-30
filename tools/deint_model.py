"""A PC model of the graphics helper's deinterlacer (brightness only), for tuning its motion test against
real frames saved from the TV with tools/shot.py (the "...-1-source-<k>-...-y.png" files of one burst).

    python tools/deint_model.py <folder> <time stamp of the burst, e.g. 204512> [crop x0 y0 x1 y1]

For every frame after the first, and both fields, it rebuilds the picture three ways (the default test,
the "strict" test, and a candidate) and prints, for each:
  comb    how far woven points stick out beyond the lines above and below them, averaged over the area
          that moved (what is seen as faint lines; lower is better)
  woven   the share of still points that were kept from the other field (full vertical detail; higher
          is better: 1.0 means no still detail was thrown away)
It also saves enlarged, contrast-boosted crops side by side for looking at.
"""
import glob
import os
import sys

import numpy as np
from PIL import Image


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def shift(a, dy=0, dx=0):
    """a[y + dy, x + dx] with the edges repeated, as the shader's clamped reads do."""
    h, w = a.shape
    ys = np.clip(np.arange(h) + dy, 0, h - 1)
    xs = np.clip(np.arange(w) + dx, 0, w - 1)
    return a[ys][:, xs]


def box(a, ry, rx):
    out = np.zeros_like(a)
    n = 0
    for dy in range(-ry, ry + 1):
        for dx in range(-rx, rx + 1):
            out += shift(a, dy, dx)
            n += 1
    return out / n


def deinterlace(cur, prev, field, mode, p=None):
    """cur, prev: frames 0..1. field: 0 shows the top field's lines (even rows), 1 the bottom's.
    Returns (picture, how much each missing point was made up 0..1, mask of missing rows)."""
    h, w = cur.shape
    a, b = shift(cur, -1), shift(cur, 1)
    a2, b2 = shift(cur, -3), shift(cur, 3)
    lo, hi = np.minimum(a, b), np.maximum(a, b)
    made = np.clip((9.0 * (a + b) - (a2 + b2)) / 16.0, lo - 0.02, hi + 0.02)
    moved = np.maximum(np.maximum(np.abs(a - shift(prev, -1)), np.abs(b - shift(prev, 1))), np.abs(cur - prev))
    comb = np.maximum(lo - cur, cur - hi)
    if mode == "default":
        k = smoothstep(0.02, 0.06, moved)
    elif mode == "strict":
        side = np.maximum(np.abs(shift(cur, 0, -1) - shift(prev, 0, -1)), np.abs(shift(cur, 0, 1) - shift(prev, 0, 1)))
        m = np.maximum(np.maximum(moved, side), 0.6 * comb)
        k = smoothstep(0.008, 0.030, m)
    elif mode == "bob":
        k = np.ones_like(cur)
    else:
        # candidate: as the default, plus: a woven point that sticks out beyond its neighbours counts as
        # moved when the area around it changed at all since the previous frame. The area change is an
        # average over a small window, which noise does not reach the way a single point's change does.
        d = np.abs(cur - prev)
        area = box(d, p["ry"], p["rx"])
        gate = smoothstep(p["a0"], p["a1"], area)
        k = np.maximum(smoothstep(p["m0"], p["m1"], moved), gate * smoothstep(p["c0"], p["c1"], comb))
    missing = (np.arange(h) % 2 != field)[:, None] & np.ones((1, w), bool)
    out = np.where(missing, cur + (made - cur) * k, cur)
    return out, k, missing


def measure(cur, prev, out, k, missing):
    d = box(np.abs(cur - prev), 2, 4)
    moving = missing & (d > 2.0 / 255.0)
    still = missing & (d < 0.6 / 255.0)
    a, b = shift(out, -1), shift(out, 1)
    stick = np.maximum(np.minimum(a, b) - out, out - np.maximum(a, b)).clip(0)
    comb = float(stick[moving].mean() * 255.0) if moving.any() else 0.0
    woven = float((1.0 - k[still]).mean()) if still.any() else 1.0
    return comb, woven, float(moving.mean() / 0.5)


CANDIDATE = dict(ry=1, rx=3, a0=0.0015, a1=0.005, c0=0.004, c1=0.016, m0=0.02, m1=0.06)

if __name__ == "__main__":
    folder, stamp = sys.argv[1], sys.argv[2]
    crop = [int(v) for v in sys.argv[3:7]] if len(sys.argv) > 6 else None
    names = sorted(glob.glob(os.path.join(folder, stamp + "-1-source-*-y.png")), key=lambda n: int(n.split("-source-")[1].split("-")[0]))
    frames = [np.asarray(Image.open(n), dtype=np.float32) / 255.0 for n in names]
    print(len(frames), "frames of", frames[0].shape[::-1] if frames else None)
    totals = {}
    tiles = []
    for i in range(1, len(frames)):
        for field in (0, 1):
            row = []
            for mode in ("default", "strict", "candidate", "bob"):
                out, k, missing = deinterlace(frames[i], frames[i - 1], field, mode, CANDIDATE)
                comb, woven, share = measure(frames[i], frames[i - 1], out, k, missing)
                totals.setdefault(mode, []).append((comb, woven))
                if crop and mode != "bob":
                    x0, y0, x1, y1 = crop
                    c = out[y0:y1, x0:x1]
                    c = np.clip((c - c.min()) / max(c.max() - c.min(), 1e-3), 0, 1)
                    row.append(Image.fromarray((c * 255).astype(np.uint8)).resize(((x1 - x0) * 4, (y1 - y0) * 4), Image.NEAREST))
            if row:
                tiles.append(row)
            print("frame %d field %d: moving share %.2f" % (i, field, share), "  ".join("%s comb %.2f woven %.2f" % (m, totals[m][-1][0], totals[m][-1][1]) for m in totals))
    for m, v in totals.items():
        print("%-9s mean comb %.3f   mean woven %.3f" % (m, np.mean([a for a, _ in v]), np.mean([b for _, b in v])))
    if tiles:
        w, h = tiles[0][0].size
        sheet = Image.new("L", (w * 3, h * min(len(tiles), 4)))
        for r, row in enumerate(tiles[:4]):
            for c, t in enumerate(row):
                sheet.paste(t, (c * w, r * h))
        name = os.path.join(folder, stamp + "-model-default-strict-candidate.png")
        sheet.save(name)
        print("saved", name)
