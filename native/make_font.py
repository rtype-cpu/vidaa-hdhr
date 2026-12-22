#!/usr/bin/env python3
"""Makes the lettering file the native app draws with, from the DejaVu fonts in fonts/. Needs Pillow.

Usage: python native/make_font.py <out file>

One set of ready-drawn letters for each size used, so the app needs no font library. Layout, all numbers
little-endian 16-bit unless said: "LTF1", number of sets; for each set: ascent, line height, number of
letters; then for each letter, in code order: code, left (signed), top, width, height, advance x 16,
and a 32-bit place of its coverage bytes (width x height) in the block that ends the file.
"""
import struct
import sys
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

HERE = Path(__file__).resolve().parent
# the order is that of enum font in livetv.c
SETS = [("DejaVuSans", 24), ("DejaVuSans", 28), ("DejaVuSans", 32), ("DejaVuSans", 40), ("DejaVuSans", 90),
        ("DejaVuSans-Bold", 26), ("DejaVuSans-Bold", 64), ("DejaVuSansMono-Bold", 34), ("DejaVuSansMono-Bold", 56)]
CODES = sorted(set(range(0x20, 0x7f)) | set(range(0xa0, 0x180)) |
               {0x2013, 0x2014, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2026, 0x20ac, 0x2122, 0x2605, 0x266a, 0x266b, 0x25cf, 0xfffd})


def main():
    head = bytearray(b"LTF1" + struct.pack("<H", len(SETS)))
    bits = bytearray()
    for name, size in SETS:
        font = ImageFont.truetype(str(HERE / "fonts" / (name + ".ttf")), size)
        ascent, descent = font.getmetrics()
        head += struct.pack("<HHH", ascent, ascent + descent, len(CODES))
        for code in CODES:
            ch = chr(code)
            x0, y0, x1, y1 = font.getbbox(ch)
            w, h = max(0, x1 - x0), max(0, y1 - y0)
            head += struct.pack("<HhhHHHI", code, x0, y0, w, h, round(font.getlength(ch) * 16), len(bits))
            if w and h:
                im = Image.new("L", (w, h), 0)
                ImageDraw.Draw(im).text((-x0, -y0), ch, font=font, fill=255)
                bits += im.tobytes()
    Path(sys.argv[1]).write_bytes(bytes(head) + bytes(bits))
    print("%s: %d sets of %d letters, %.1f MB" % (sys.argv[1], len(SETS), len(CODES), (len(head) + len(bits)) / 1e6))


main()
