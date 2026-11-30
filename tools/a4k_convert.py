"""Turns Anime4K's shader files (https://github.com/bloc97/Anime4K, MIT licence) into the form this
project's graphics programs use, and writes them out as one C header.

    python tools/a4k_convert.py <folder with Anime4K's .glsl files> <output .h> <name>=<file> [<name>=<file> ...]
    e.g.  restore_s=Anime4K_Restore_CNN_S upscale_s=Anime4K_Upscale_CNN_x2_S

Anime4K's files are written for the mpv player: each "pass" is a small program with notes saying which
earlier results it reads (BIND), where its own result goes (SAVE) and how big that is. mpv supplies a few
helper words for each result it binds (X_tex, X_texOff, X_pos, X_pt, X_size). Here each pass becomes a
complete OpenGL ES 3.0 fragment shader with those words defined, and a small table says what it reads
and writes. Nothing in the arithmetic is changed: the weights stay exactly as Anime4K's authors trained
them.

The header carries Anime4K's copyright notice, as its licence asks.
"""
import os
import re
import sys

FAST = "--fast" in sys.argv       # each point read once and half-precision sums: see below
args = [a for a in sys.argv[1:] if a != "--fast"]
src_dir, out_path, models = args[0], args[1], [a.split("=") for a in args[2:]]

NOTICE = '''/* The shader programs in this file are from Anime4K (https://github.com/bloc97/Anime4K), made into
 * OpenGL ES 3.0 form by tools/a4k_convert.py. The weights are Anime4K's, unchanged.
 *
 * MIT License
 *
 * Copyright (c) 2019-2021 bloc97
 * All rights reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */
'''


def c_string(text):
    out = []
    for line in text.split("\n"):
        out.append('    "' + line.replace("\\", "\\\\").replace('"', '\\"') + '\\n"')
    return "\n".join(out)


parts = [NOTICE, "#ifndef LIVETV_A4K_SHADERS_H\n#define LIVETV_A4K_SHADERS_H\n",
         "#define A4K_MAX_BINDS 9\n"
         "struct a4k_pass {\n"
         "    const char *save;                   /* the name its result is kept under (\"MAIN\" replaces the picture) */\n"
         "    const char *bind[A4K_MAX_BINDS];    /* the results it reads */\n"
         "    int binds;\n"
         "    int twice;                          /* 1: its result is twice the width and height of what it reads */\n"
         "    const char *fs;                     /* the fragment shader */\n"
         "};\n"]
for name, base in models:
    text = open(os.path.join(src_dir, base + ".glsl"), encoding="utf-8").read()
    rows = []
    for i, body in enumerate(text.split("//!DESC")[1:]):
        binds = re.findall(r"//!BIND (\w+)", body)
        save = re.search(r"//!SAVE (\w+)", body).group(1)
        twice = 1 if re.search(r"//!WIDTH \w+\.w 2 \*", body) else 0
        if len(binds) > 9:
            raise SystemExit("%s: a pass reads more than nine results" % base)
        code = "\n".join(l for l in body.split("\n")[1:] if not l.startswith("//!"))
        if FAST:
            # Anime4K reads every neighbouring point twice, once for its positive part and once for its
            # negative part. Here each of the nine points is read once and kept; the sums are unchanged.
            pairs = re.findall(r"#define go_(\d+)\(x_off, y_off\) \(max\((-?)\((\w+)_texOff\(vec2\(x_off, y_off\)\)\), 0\.0\)\)", code)
            sources = sorted(set(t for _, _, t in pairs))
            if pairs:
                for g, sign, t in pairs:
                    code = re.sub(r"#define go_%s\(x_off, y_off\) .*" % g,
                                  "#define go_%s(x_off, y_off) (max(%s%s_kept[int(y_off) * 3 + int(x_off) + 4], 0.0))" % (g, sign, t), code)
                fill = "".join("    vec4 %s_kept[9];\n    for (int ky = -1; ky <= 1; ky++) for (int kx = -1; kx <= 1; kx++) %s_kept[ky * 3 + kx + 4] = %s_texOff(vec2(float(kx), float(ky)));\n"
                               % (t, t, t) for t in sources)
                code = code.replace("vec4 hook() {\n", "vec4 hook() {\n" + fill, 1)
        head = ["#version 300 es", "precision %s float;" % ("mediump" if FAST else "highp"), "precision %s sampler2D;" % ("mediump" if FAST else "highp"), "in vec2 v_pos;", "out vec4 o;"]
        for b in binds:
            head += ["uniform sampler2D %s;" % b,
                     "#define %s_pos v_pos" % b,
                     "#define %s_pt (1.0 / vec2(textureSize(%s, 0)))" % (b, b),
                     "#define %s_size vec2(textureSize(%s, 0))" % (b, b),
                     "#define %s_tex(p) texture(%s, p)" % (b, b),
                     "#define %s_texOff(off) texture(%s, v_pos + (off) * %s_pt)" % (b, b, b)]
        fs = "\n".join(head) + "\n" + code.strip() + "\nvoid main() { o = hook(); }"
        parts.append("static const char a4k_%s_fs%d[] =\n%s;\n" % (name, i, c_string(fs)))
        rows.append('    { "%s", { %s }, %d, %d, a4k_%s_fs%d },' % (save, ", ".join('"%s"' % b for b in binds), len(binds), twice, name, i))
    parts.append("static const struct a4k_pass a4k_%s[] = {\n%s\n};\n#define A4K_%s_PASSES %d\n" % (name, "\n".join(rows), name.upper(), len(rows)))
parts.append("#endif\n")
open(out_path, "w", encoding="utf-8", newline="\n").write("\n".join(parts))
print("wrote", out_path, os.path.getsize(out_path), "bytes;", ", ".join(n for n, _ in models))
