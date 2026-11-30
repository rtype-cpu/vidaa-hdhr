"""Runs Anime4K's shaders (https://github.com/bloc97/Anime4K, MIT licence) on the PC, on real frames
recorded from the TV (tools/rec.py's "...-frames.npz"), beside two of tools/cartoon_try.py's columns.

    python tools/anime4k_try.py <folder with Anime4K's .glsl files> <frames.npz> <frame number> <output folder> [x0,y0,x1,y1 ...]

Anime4K's shaders are small neural networks written out as graphics-chip programs for the mpv player:
each pass adds up nine neighbouring points of an earlier pass, weighted by the numbers in the file. This
reads those numbers and does the same sums with ordinary arithmetic, so what comes out is what the
shader would draw (the passes' own forms are checked for; a file laid out differently is refused).
The shader files are not part of this repository: fetch them from Anime4K's glsl/Restore and
glsl/Upscale folders.

Columns (the frame is taken whole, as broadcast, in every one):
  C whole frames       bicubic to 1920x1080, nothing else (as in cartoon_try.py)
  E cleaned, light     cartoon_try.py's column E
  G A4K upscale M      Anime4K's x2 upscaler, medium size
  H A4K restore+up M   its "restore" network first, then the upscaler (its mode A, for good sources)
  I A4K soft+up M      the softer restore, then the upscaler (its mode B, for blurry or noisy sources)
  J A4K restore+up S   as H with the small networks, which are the ones a TV's graphics chip might manage

Not for a release: a checking tool.
"""
import os
import re
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import deint_model as dm

shader_dir, npz, k, out_dir = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4]
boxes = [tuple(int(v) for v in a.split(",")) for a in sys.argv[5:]]
d = np.load(npz)
Y, U, V = d["y"], d["u"], d["v"]
n, h, w = Y.shape
k = max(3, min(n - 3, k))
os.makedirs(out_dir, exist_ok=True)
NUM = r"-?[0-9.]+(?:e-?[0-9]+)?"


def moved(a, dy, dx):
    """a[y + dy, x + dx], the edge repeated."""
    hh, ww = a.shape[:2]
    ys = np.clip(np.arange(hh) + dy, 0, hh - 1)
    xs = np.clip(np.arange(ww) + dx, 0, ww - 1)
    return a[ys][:, xs]


def run_shader(path, main):
    """main: height x width x 4 (red, green, blue, 1), 0..1. Returns the shader's MAIN afterwards."""
    text = open(path, encoding="utf-8").read()
    tex = {"MAIN": main}
    for body in text.split("//!DESC")[1:]:
        save = re.search(r"//!SAVE (\w+)", body).group(1)
        if "Depth-to-Space" in body.split("\n")[0]:
            last = tex["conv2d_last_tf"]
            hh, ww = last.shape[:2]
            up = np.zeros((hh * 2, ww * 2), np.float32)
            for iy in range(2):
                for ix in range(2):
                    up[iy::2, ix::2] = last[:, :, iy * 2 + ix]
            big = np.asarray([np.asarray(Image.fromarray(tex["MAIN"][:, :, c]).resize((ww * 2, hh * 2), Image.BILINEAR)) for c in range(4)]).transpose(1, 2, 0)
            tex["MAIN"] = big + up[:, :, None]
            continue
        go = {}
        for m in re.finditer(r"#define go_(\d+)\(x_off, y_off\) \((.*)\)\s*$", body, re.M):
            src = re.search(r"(\w+)_texOff", m.group(2)).group(1)
            go[int(m.group(1))] = (src, "max(-(" in m.group(2), "max(" in m.group(2))
        result = None
        terms = re.findall(r"result \+?= mat4\(([^)]*)\) \* go_(\d+)\((%s), (%s)\);" % (NUM, NUM), body)
        if not terms:
            # the gathering pass: one point of each earlier pass, no neighbours ("g_3" in place of "go_3(x, y)")
            for m in re.finditer(r"#define g_(\d+) \((.*)\)\s*$", body, re.M):
                src = re.search(r"(\w+)_tex\(", m.group(2)).group(1)
                go[int(m.group(1))] = (src, "max(-(" in m.group(2), "max(" in m.group(2))
            terms = [(nums, g, "0", "0") for nums, g in re.findall(r"result \+?= mat4\(([^)]*)\) \* g_(\d+);", body)]
        if not terms or not go:
            raise SystemExit("a pass of %s is not laid out as expected: %s" % (os.path.basename(path), body.split("\n")[0]))
        for nums, g, xo, yo in terms:
            m4 = np.array([float(v) for v in nums.split(",")], np.float32).reshape(4, 4).T     # the file lists columns
            src, negate, relu = go[int(g)]
            x = moved(tex[src], int(float(yo)), int(float(xo)))
            if negate:
                x = -x
            if relu:
                x = np.maximum(x, 0)
            part = x @ m4.T
            result = part if result is None else result + part
        bias = re.search(r"result \+= vec4\(([^)]*)\);", body)
        if bias:
            result = result + np.array([float(v) for v in bias.group(1).split(",")], np.float32)
        if "return result + MAIN_tex(MAIN_pos);" in body:
            result = result + tex["MAIN"]
        elif "return result;" not in body:
            raise SystemExit("a pass of %s ends in a way not known here" % os.path.basename(path))
        tex[save] = result.astype(np.float32)
    return tex["MAIN"]


def to_img(a):
    return Image.fromarray((np.clip(a, 0, 1) * 255 + 0.5).astype(np.uint8))


def rgb_of(y, u, v):
    yy = (y * 255 - 16.0) * (255.0 / 219.0)
    uu, vv = (u - 128.0) * (255.0 / 224.0), (v - 128.0) * (255.0 / 224.0)
    return np.clip(np.stack([yy + 1.402 * vv, yy - 0.344136 * uu - 0.714136 * vv, yy + 1.772 * uu], 2), 0, 255)


def bilateral(a, radius, sigma_s, sigma_r):
    acc, wsum = np.zeros_like(a), np.zeros_like(a)
    for dy in range(-radius, radius + 1):
        for dx in range(-radius, radius + 1):
            b = dm.shift(a, dy, dx)
            wgt = np.exp(-(dy * dy + dx * dx) / (2 * sigma_s ** 2)) * np.exp(-((b - a) ** 2) / (2 * sigma_r ** 2))
            acc += b * wgt
            wsum += wgt
    return acc / wsum


def limited_sharpen(a, radius, amount):
    blur = np.asarray(to_img(a).filter(ImageFilter.GaussianBlur(radius)), dtype=np.float32) / 255
    sharp = a + amount * (a - blur)
    lo, hi = a.copy(), a.copy()
    for dy in (-2, 0, 2):
        for dx in (-2, 0, 2):
            b = dm.shift(a, dy, dx)
            lo, hi = np.minimum(lo, b), np.maximum(hi, b)
    return np.clip(sharp, lo, hi)


whole = Y[k].astype(np.float32) / 255
# colour at source size for the networks, at screen size for the plain columns
us = np.asarray(Image.fromarray(U[k]).resize((w, h), Image.BILINEAR), dtype=np.float32)
vs = np.asarray(Image.fromarray(V[k]).resize((w, h), Image.BILINEAR), dtype=np.float32)
ub = np.asarray(Image.fromarray(U[k]).resize((1920, 1080), Image.BICUBIC), dtype=np.float32)
vb = np.asarray(Image.fromarray(V[k]).resize((1920, 1080), Image.BICUBIC), dtype=np.float32)
source = np.concatenate([rgb_of(whole, us, vs) / 255.0, np.ones((h, w, 1))], 2).astype(np.float32)


def plain(y, how):
    return Image.fromarray(rgb_of(np.asarray(to_img(y).resize((1920, 1080), how), dtype=np.float32) / 255, ub, vb).astype(np.uint8))


def a4k(*names):
    x = source
    for name in names:
        x = run_shader(os.path.join(shader_dir, name + ".glsl"), x)
    return Image.fromarray((np.clip(x[:, :, :3], 0, 1) * 255 + 0.5).astype(np.uint8)).resize((1920, 1080), Image.LANCZOS)


clean = bilateral(whole, 3, 1.8, 7.0 / 255)
e_y = limited_sharpen(np.asarray(to_img(clean).resize((1920, 1080), Image.LANCZOS), dtype=np.float32) / 255, 1.4, 0.7)
pictures = [
    ("C whole frames", plain(whole, Image.BICUBIC)),
    ("E cleaned, light", Image.fromarray(rgb_of(e_y, ub, vb).astype(np.uint8))),
    ("G A4K upscale M", a4k("Anime4K_Upscale_CNN_x2_M")),
    ("H A4K restore+up M", a4k("Anime4K_Restore_CNN_M", "Anime4K_Upscale_CNN_x2_M")),
    ("I A4K soft+up M", a4k("Anime4K_Restore_CNN_Soft_M", "Anime4K_Upscale_CNN_x2_M")),
    ("J A4K restore+up S", a4k("Anime4K_Restore_CNN_S", "Anime4K_Upscale_CNN_x2_S")),
]
stem = os.path.join(out_dir, "frame%03d" % k)
for name, img in pictures:
    img.save("%s-%s.png" % (stem, name.replace(",", "").replace("+", "-").replace(" ", "-")))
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
sheet.save(stem + "-anime4k-closeups.png")
print("saved", stem + "-anime4k-closeups.png", sheet.size, "and", len(pictures), "full pictures")
