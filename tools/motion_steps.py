"""For a burst saved with tools/shot.py (count 8): how far the picture actually moved between each
pair of consecutive output pictures, found by sliding one over the other, for the main picture and for
a strip along the bottom (a scrolling ticker, if there is one).

    python tools/motion_steps.py <folder> [<folder> ...]

Pictures come in pairs made from one frame (1st-2nd, 3rd-4th, ...). Interlaced video moves between
every picture. One-moment (25-a-second) material does not move inside a pair, only between pairs.
"""
import glob
import os
import sys

import numpy as np
from PIL import Image


def load(folder):
    outs = sorted(glob.glob(os.path.join(folder, '*-2-ours-*-y.png')), key=lambda n: int(n.split('-ours-')[1].split('-')[0]))
    stamps = sorted(set(os.path.basename(n).split('-')[0] for n in outs))
    outs = [n for n in outs if os.path.basename(n).startswith(stamps[-1])]
    return [np.asarray(Image.open(n).resize((960, 540), Image.BILINEAR), dtype=np.float32) for n in outs]


def best(a, b, r0, r1, c0, c1, m=12):
    A = a[r0:r1, c0:c1]
    out = (1e9, 0, 0)
    for dy in range(-3, 4):
        for dx in range(-m, m + 1):
            e = np.abs(A - b[r0 + dy:r1 + dy, c0 + dx:c1 + dx]).mean()
            if e < out[0]:
                out = (e, dx, dy)
    still = np.abs(A - b[r0:r1, c0:c1]).mean()
    return out + (still,)


for folder in sys.argv[1:]:
    Y = load(folder)
    for name, (r0, r1, c0, c1) in (('main picture', (40, 480, 240, 940)), ('bottom strip', (508, 532, 240, 940))):
        res = [best(Y[i], Y[i + 1], r0, r1, c0, c1) for i in range(len(Y) - 1)]
        print('%-14s %-13s step in half-size points (x,y):' % (folder, name),
              ' '.join('(%+d,%+d)' % (dx, dy) for e, dx, dy, s in res),
              '| change if not moved:', ' '.join('%.1f' % s for e, dx, dy, s in res))
