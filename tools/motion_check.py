"""Looks at a burst saved with tools/shot.py (count 8) and reports how the picture changes from one
output picture to the next, which is what shows stutter, repeated pictures and wrong field order.

    python tools/motion_check.py <folder>

For real interlaced video each picture is a new moment, so the change from one to the next is steady.
Film or 25-a-second material carried in an interlaced stream has two fields of the same moment: the
change is near zero inside a frame and large between frames (zero, big, zero, big). The wrong field
order goes back and forth: small, large, small, large, with neither near zero.
"""
import glob
import os
import sys

import numpy as np
from PIL import Image

folder = sys.argv[1]
stamps = sorted(set(os.path.basename(n).split('-')[0] for n in glob.glob(os.path.join(folder, '*-2-ours-*-y.png'))))
for st in stamps:
    outs = sorted(glob.glob(os.path.join(folder, st + '-2-ours-*-y.png')), key=lambda n: int(n.split('-ours-')[1].split('-')[0]))
    Y = [np.asarray(Image.open(n).resize((480, 270)), dtype=np.float32) for n in outs]
    f = [n.split('-ours-')[1].split('-')[1] for n in outs]
    d = [float(np.abs(Y[i + 1] - Y[i]).mean()) for i in range(len(Y) - 1)]
    d2 = [float(np.abs(Y[i + 2] - Y[i]).mean()) for i in range(len(Y) - 2)]
    print(st, 'fields', ' '.join(f))
    print('   change, one picture to the next:', ' '.join('%.2f' % x for x in d))
    print('   change, two pictures apart:     ', ' '.join('%.2f' % x for x in d2))
    src = sorted(glob.glob(os.path.join(folder, st + '-1-source-*-y.png')), key=lambda n: int(n.split('-source-')[1].split('-')[0]))
    for n in src:
        s = np.asarray(Image.open(n), dtype=np.float32)
        between = np.abs(s[1:-1] - 0.5 * (s[:-2] + s[2:])).mean()
        within = 0.5 * np.abs(s[2:] - s[:-2]).mean()
        top, bottom = s[0::2], s[1::2]
        print('   source frame %s: difference between its two fields %.2f (line roughness %.2f, %.2f within a field)'
              % (n.split('-source-')[1].split('-')[0], float(np.abs(top - bottom).mean()), between, within))
