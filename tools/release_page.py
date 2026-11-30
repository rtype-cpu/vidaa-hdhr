"""Makes the release form of the tile page: the page with the test tools cut out.

    python tools/release_page.py tile/tvplayer.template.html <output file>

Everything from a line containing DEBUG-BEGIN up to and including the next line containing DEBUG-END is
left out (the picture experiments behind the 9999 code, and the test picture modes). The release builds of
the relay and the helper are made without -DTVGPU_DEBUG_TOOLS, which leaves out their test tools too.
"""
import sys

src, dst = sys.argv[1], sys.argv[2]
out, cutting, cut = [], False, 0
for line in open(src, encoding="utf-8").read().split("\n"):
    if "DEBUG-BEGIN" in line and "DEBUG-END" not in line and not line.lstrip().startswith("*"):
        if cutting:
            sys.exit("DEBUG-BEGIN inside a DEBUG-BEGIN block")
        cutting = True
        cut += 1
        continue
    if "DEBUG-END" in line and not line.lstrip().startswith("*"):
        if not cutting:
            sys.exit("DEBUG-END without a DEBUG-BEGIN")
        cutting = False
        continue
    if not cutting:
        out.append(line)
if cutting:
    sys.exit("a DEBUG-BEGIN block is not closed")
open(dst, "w", encoding="utf-8", newline="\n").write("\n".join(out))
print("%d test blocks cut; %d lines written to %s" % (cut, len(out), dst))
