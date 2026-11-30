"""Which field of each frame is the earlier one, measured from the picture itself.

    python tools/field_order.py <folder> [<folder> ...]

Takes the decoded frames of a burst saved with tools/shot.py (the "1-source" pictures: consecutive
frames, both fields woven) and finds how far each field has moved sideways from the top field of the
first frame, by sliding one over the other. With something moving steadily across the picture, the
fields in the order they were filmed are evenly spaced:

    top first      top 0, bottom 1, next top 2, next bottom 3      (in steps of one field's movement)
    bottom first   top 0, bottom -1, next top 2, next bottom 1

A frame whose two fields are in the other order than the helper assumes is shown with its halves
swapped in time, which is seen as movement that goes forward and back.
Not for a release: a checking tool.
"""
import glob
import os
import sys

import numpy as np
from PIL import Image


def shift_between(a, b, most=48):
    """how many points b is to the right of a (whole columns), by the smallest difference"""
    best, where = None, 0
    core = slice(most, a.shape[1] - most)
    for dx in range(-most, most + 1):
        d = np.abs(a[:, core] - np.roll(b, -dx, axis=1)[:, core]).mean()
        if best is None or d < best:
            best, where = d, dx
    return where, best


for folder in sys.argv[1:]:
    names = sorted(glob.glob(os.path.join(folder, "*-1-source-*-y.png")), key=lambda n: int(n.split("-source-")[1].split("-")[0]))
    frames = [np.asarray(Image.open(n), dtype=np.float32) for n in names]
    if len(frames) < 2:
        print(folder, "needs at least two source frames")
        continue
    h = frames[0].shape[0] // 2 * 2
    fields = []
    for f in frames:
        for parity in (0, 1):
            g = f[parity:h:2]
            # a band across the middle, at half width, lines averaged in fours: sideways movement is what is measured
            g = g[g.shape[0] // 4: g.shape[0] * 3 // 4]
            g = g[: g.shape[0] // 4 * 4].reshape(-1, 4, g.shape[1]).mean(1)
            fields.append(g[:, : g.shape[1] // 2 * 2].reshape(g.shape[0], -1, 2).mean(2))
    where = [0]
    for k in range(1, len(fields)):
        dx, left = shift_between(fields[k - 1], fields[k])
        where.append(where[-1] + dx)
    # the same, each field against the first frame's top field two apart (tops with tops), as a check
    line = "  ".join("frame %d: top %+d bottom %+d" % (k, where[2 * k], where[2 * k + 1]) for k in range(len(frames)))
    tops = [where[2 * k] for k in range(len(frames))]
    per_frame = (tops[-1] - tops[0]) / max(1, len(frames) - 1)
    inside = np.mean([where[2 * k + 1] - where[2 * k] for k in range(len(frames))])
    verdict = "not enough sideways movement to tell"
    if abs(per_frame) >= 4:
        r = inside / per_frame
        verdict = ("top field first" if 0.2 < r < 0.8 else "bottom field first" if -0.8 < r < -0.2 else
                   "the two fields are one moment" if abs(r) <= 0.2 else "unclear") + " (the bottom field is %.2f of a frame's movement from its top field)" % r
    print("%s\n   positions in half-width points: %s\n   movement %.1f a frame: %s" % (folder, line, per_frame, verdict))
