#!/usr/bin/env python3
"""Builds Live TV HDHR as an alvidaa Lane 4 app: native/dist/livetv-hdhr-<version>.tar.gz

Usage: python native/build.py --converter <the ffmpeg from build_converter.py>

Compiles the app, the relay and the graphics helper as release builds (no test tools), and prints the
package's SHA-256. The same input always gives the same bytes. Needs Zig (tools/zigpath) and Pillow."""
import argparse, gzip, hashlib, io, shutil, subprocess, sys, tarfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
VERSION = "0.2.0"
OUT = REPO / "build" / "native"
RELAY = ["hdhr-relay.c", "eit.c", "subs.c", "shape.c", "hdhrctl.c", "psip.c", "cc608.c"]
README = """Live TV HDHR %s: live TV from an HDHomeRun, packed for alvidaa's Lane 4 launcher.
Source: https://github.com/rtype-cpu/vidaa-hdhr
What the programs are made from, and the licences: THIRD-PARTY.md and licenses/.
""" % VERSION


def sh(*cmd):
    git_bash = Path("C:/Program Files/Git/bin/bash.exe")            # plain "bash" on Windows can be WSL's
    exe = str(git_bash) if git_bash.is_file() else shutil.which("bash")
    subprocess.run([exe, "tools/tvcc", *cmd], cwd=REPO, check=True)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--converter", required=True)
    a = p.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    subprocess.run([sys.executable, str(HERE / "make_font.py"), str(OUT / "letters.bin")], check=True)
    sh("-O2", "-s", "-Wall", "-o", "build/native/livetv", "native/livetv.c", "-ldl", "-lpthread")
    sh("-O2", "-s", "-Wall", "-o", "build/native/hdhr-fetch", "native/fetch.c", "-ldl")
    sh("-O2", "-s", "-Wall", "-Irelay", "-o", "build/native/hdhr-relay", *["relay/" + f for f in RELAY if (REPO / "relay" / f).is_file()])
    sh("-O2", "-s", "-Wall", "-o", "build/native/tvgpu-helper", "src/tvgpu_helper.c", "-ldl", "-lrt", "-lpthread", "-lm")
    text = lambda f: f.read_bytes().replace(b"\r\n", b"\n")
    files = {"app.json": text(HERE / "app.json"), "icon.png": (REPO / "tile" / "hdhr.png").read_bytes(), "README.txt": README.encode(),
             "letters.bin": (OUT / "letters.bin").read_bytes(), "cacert.pem": text(HERE / "cacert.pem"), "bin/start.sh": text(HERE / "start.sh"),
             "bin/media-helper.js": text(REPO / "relay" / "media-helper.js"), "bin/ffmpeg": Path(a.converter).read_bytes(),
             "LICENSE": text(REPO / "LICENSE"), "NOTICE": text(REPO / "NOTICE"), "THIRD-PARTY.md": text(REPO / "THIRD-PARTY.md"),
             "licenses/DejaVu-LICENSE.txt": text(HERE / "fonts" / "DejaVu-LICENSE"),
             "licenses/alvidaa-LICENSE.txt": text(HERE / "ALVIDAA-LICENSE")}
    for n in ("livetv", "hdhr-relay", "hdhr-fetch", "tvgpu-helper"):
        files["bin/" + n] = (OUT / n).read_bytes()
    for f in sorted((REPO / "licenses").rglob("*")):
        if f.is_file():
            files["licenses/" + f.relative_to(REPO / "licenses").as_posix()] = text(f)
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w", format=tarfile.USTAR_FORMAT) as tar:
        for n in sorted(files):
            info = tarfile.TarInfo(n)
            info.size = len(files[n])
            info.mode = 0o755 if n.startswith("bin/") and not n.endswith(".js") else 0o644
            tar.addfile(info, io.BytesIO(files[n]))
    dist = HERE / "dist"
    dist.mkdir(exist_ok=True)
    packed = io.BytesIO()
    with gzip.GzipFile(filename="", fileobj=packed, mode="wb", mtime=0, compresslevel=9) as z:
        z.write(raw.getvalue())
    out = dist / ("livetv-hdhr-%s.tar.gz" % VERSION)
    out.write_bytes(packed.getvalue())
    print("%s: %d files, %.1f MB\nsha256 %s" % (out, len(files), len(packed.getvalue()) / 1e6, hashlib.sha256(packed.getvalue()).hexdigest()))


main()
