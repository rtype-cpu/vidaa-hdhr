#!/usr/bin/env python3
"""Builds the files the installer copies to the TV, and optionally a zip to hand to other people.

    python installer/make_release.py                 release build into prebuilt/
    python installer/make_release.py --dev           a test build, with the checking tools, into prebuilt-dev/
    python installer/make_release.py --zip           also write dist/vidaa-hdhr-<date>.zip

A release build leaves the checking tools out:
  - the relay and the graphics helper are compiled without TVGPU_DEBUG_TOOLS (saved pictures, the
    six-second recording, the timing record);
  - everything between a DEBUG-BEGIN and a DEBUG-END mark is cut out of the tile's page;
  - tools/shot.py, tools/rec.py, the picture models and the test scripts are not part of the zip.
A --dev build keeps all of that, for the TV the project is developed on:
    python installer/install.py --from prebuilt-dev

The converter (FFmpeg with this project's additions) is not built here: build it first with
build_converter.py, or point at one with --converter. The launcher service belongs to the vidaa-retro
project; --launcher <a copy of vidaa-retro> puts it in the release so that the installer can set it up
on a TV that has none.

Before anything is written to a zip, every file going into it is searched for things that must not be
published: home network addresses, a user's home folder, an e-mail address, a private key, and anything
that looks like a launcher token. A find stops the release.
"""
import argparse
import datetime
import hashlib
import os
import re
import shutil
import subprocess
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
TODAY = datetime.date.today().strftime("%Y-%m-%d")
TARGET = ["-target", "arm-linux-gnueabihf.2.31", "-mcpu=cortex_a73"]

# what goes into the zip beside prebuilt/ (folders are taken whole)
ZIP_FILES = ["install.bat", "uninstall.bat", "README.md", "SECURITY.md", "LICENSE", "NOTICE", "THIRD-PARTY.md",
             "installer/install.py", "installer/tvcheck.sh", "installer/README.md", "installer/AI-INSTALL.md"]
ZIP_FOLDERS = ["docs", "licenses"]
NEVER = ("tools/shot.py", "tools/rec.py", "tools/deint_model.py", "tools/enhance_try.py", "tools/motion_check.py", "tools/motion_steps.py",
         "tools/gpu_direct.c", "tools/hdhr_find.c", "tools/v4l2enc.c", "tv/direct_hd.sh", "tv/direct_hw.sh", "TESTING.md")
# what a release build must not contain: names only the checking tools use
DEBUG_STRINGS = (b"tvgpu-shot", b"tvgpu-rec", b"/chip/", b"/pagestate", b"hdhr-test-clip", b"tvgpu-phase")


def find_zig(given):
    """The Zig compiler: --zig, then $ZIG, then the one line in tools/zig.local, then `zig` on the PATH."""
    local = os.path.join(REPO, "tools", "zig.local")
    for candidate in (given, os.environ.get("ZIG"), open(local).read().strip() if os.path.isfile(local) else None, shutil.which("zig")):
        if candidate and (os.path.isfile(candidate) or shutil.which(candidate)):
            return candidate
    sys.exit("The Zig compiler was not found. Give it with --zig, set ZIG, or put its path in tools/zig.local.")


def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        sys.exit("FAILED: %s\n%s" % (" ".join(cmd), r.stderr.strip()[-3000:]))
    warnings = [l for l in r.stderr.splitlines() if "warning" in l]
    if warnings:
        print("    %d warning(s); the first: %s" % (len(warnings), warnings[0].strip()))


def strip_debug(text):
    """Cuts every block from a line holding DEBUG-BEGIN to the line holding DEBUG-END, both included."""
    out, inside, cut = [], False, 0
    for line in text.split("\n"):
        comment = line.lstrip().startswith("*")       # a mark named inside a comment block is not a mark
        if "DEBUG-BEGIN" in line and "DEBUG-END" not in line and not comment:
            if inside:
                sys.exit("The page has a DEBUG-BEGIN inside another one.")
            inside = True
            cut += 1
            continue
        if "DEBUG-END" in line and not comment:
            if not inside:
                sys.exit("The page has a DEBUG-END with no DEBUG-BEGIN before it.")
            inside = False
            continue
        if not inside:
            out.append(line)
    if inside:
        sys.exit("The page has a DEBUG-BEGIN that is never closed.")
    return "\n".join(out), cut


# things that must never be published. Each: (what it is, pattern)
PRIVATE = [
    ("a home network address", re.compile(rb"(?<![0-9.])(?:192\.168|10\.\d{1,3}|172\.(?:1[6-9]|2\d|3[01]))\.\d{1,3}\.\d{1,3}(?![0-9])")),
    ("a user's home folder", re.compile(rb"(?i)(?:[A-Z]:[\\/]+Users[\\/]+|/home/|/Users/)[A-Za-z0-9._-]+")),
    ("an e-mail address", re.compile(rb"[A-Za-z0-9._%+-]+@(?!users\.noreply\.github\.com)[A-Za-z0-9-]+\.(?:com|net|org|au|io)\b")),
    ("a private key", re.compile(rb"-----BEGIN [A-Z ]*PRIVATE KEY-----")),
    ("something like a launcher token", re.compile(rb"(?i)token['\"]?\s*[:=]\s*['\"][0-9a-f]{24,}['\"]")),
]
ALLOWED = (b"noreply@anthropic.com", b"127.0.0.1", b"ffmpeg-devel@ffmpeg.org")


def private_finds(path):
    data = open(path, "rb").read()
    finds = []
    for what, pattern in PRIVATE:
        for m in pattern.finditer(data):
            text = m.group(0)
            if any(text in ok or ok in text for ok in ALLOWED):
                continue
            if what == "a home network address" and text.startswith(b"10.") and not path.endswith((".md", ".py", ".sh", ".html", ".txt", ".bat")):
                continue                              # version numbers inside compiled programs look like 10.x.x.x
            if what == "an e-mail address" and not path.endswith((".md", ".py", ".sh", ".html", ".txt", ".bat")):
                continue                              # FFmpeg and musl carry their authors' addresses
            finds.append((what, text.decode("latin1")))
    return finds


def main():
    p = argparse.ArgumentParser(description="Builds the files the Live TV HDHR installer copies to the TV.")
    p.add_argument("--dev", action="store_true", help="keep the checking tools (a test build), into prebuilt-dev/")
    p.add_argument("--zig", default=None, help="the Zig compiler (default: $ZIG, tools/zig.local, or zig on the PATH)")
    p.add_argument("--converter", default=None, help="the built converter (default: build-converter/ffmpeg)")
    p.add_argument("--launcher", default=None, help="a copy of the vidaa-retro project: its launcher service is put in the release")
    p.add_argument("--zip", action="store_true", help="also write dist/vidaa-hdhr-<date>.zip (release builds only)")
    a = p.parse_args()
    if a.zip and a.dev:
        sys.exit("A --dev build holds the checking tools and is not for handing on: no zip is made from it.")
    zig = find_zig(a.zig)
    out = os.path.join(REPO, "prebuilt-dev" if a.dev else "prebuilt")
    os.makedirs(out, exist_ok=True)
    define = ["-DTVGPU_DEBUG_TOOLS"] if a.dev else []
    strip = [] if a.dev else ["-s"]
    print("%s build into %s" % ("Test (with checking tools)" if a.dev else "Release", out))

    # the relay: every .c file in relay/ (the now-and-next and subtitle readers come in when the relay uses them)
    sources = sorted(os.path.join(REPO, "relay", f) for f in os.listdir(os.path.join(REPO, "relay")) if f.endswith(".c"))
    print("  relay        from %s" % ", ".join(os.path.basename(s) for s in sources))
    run([zig, "cc"] + TARGET + ["-O2", "-Wall"] + define + strip + ["-o", os.path.join(out, "hdhr-relay")] + sources)
    print("  graphics helper")
    run([zig, "cc"] + TARGET + ["-O2", "-Wall"] + define + strip + ["-o", os.path.join(out, "tvgpu-helper"), os.path.join(REPO, "src", "tvgpu_helper.c"),
                                                                     "-ldl", "-lrt", "-lpthread", "-lm"])
    for stray in ("hdhr-relay.pdb", "tvgpu-helper.pdb"):
        if os.path.exists(os.path.join(out, stray)):
            os.remove(os.path.join(out, stray))

    converter = a.converter or os.path.join(REPO, "build-converter", "ffmpeg")
    if not os.path.isfile(converter):
        sys.exit("The converter is not at %s. Build it with build_converter.py, or give one with --converter." % converter)
    shutil.copyfile(converter, os.path.join(out, "ffmpeg"))
    print("  converter    copied from %s" % converter)

    page = open(os.path.join(REPO, "tile", "tvplayer.template.html"), encoding="utf-8").read()
    if "@TOKEN@" not in page:
        sys.exit("tile/tvplayer.template.html has no @TOKEN@ placeholder.")
    if a.dev:
        print("  page         as it is, checking tools included")
    else:
        tool = os.path.join(REPO, "tools", "release_page.py")
        if os.path.isfile(tool):                  # the page's own tool, kept beside the page's source: use it, so the two never disagree
            r = subprocess.run([sys.executable, tool, os.path.join(REPO, "tile", "tvplayer.template.html"), os.path.join(out, "tvplayer.html")],
                               capture_output=True, text=True)
            if r.returncode:
                sys.exit("tools/release_page.py failed: %s" % (r.stderr or r.stdout).strip())
            page = open(os.path.join(out, "tvplayer.html"), encoding="utf-8").read()
            print("  page         " + r.stdout.strip().split(";")[0])
        else:
            page, cut = strip_debug(page)
            print("  page         %d checking block(s) cut out" % cut if cut else "  page         no DEBUG-BEGIN marks in it: nothing was cut")
        if "DEBUG-BEGIN" in "".join(l for l in page.splitlines() if not l.lstrip().startswith("*")) or "@TOKEN@" not in page:
            sys.exit("The release page still has a DEBUG mark in it, or has lost its @TOKEN@ placeholder.")
        for name in ("hdhr-relay", "tvgpu-helper"):
            data = open(os.path.join(out, name), "rb").read()
            left = [s.decode() for s in DEBUG_STRINGS if s in data]
            if left and (name == "hdhr-relay" or "tvgpu-phase" in left):   # the phase file is acted on, not a signal: never in a release
                sys.exit("The release build of %s still holds checking-tool names: %s" % (name, ", ".join(left)))
            if left:                              # the helper keeps the code but ignores the signals that reach it
                print("  note         %s still holds the names %s: the code is there but switched off (its signals are ignored)" % (name, ", ".join(left)))
        print("  checked      the relay has no /chip/ address")
    open(os.path.join(out, "tvplayer.html"), "w", encoding="utf-8", newline="\n").write(page)
    shutil.copyfile(os.path.join(REPO, "tile", "hdhr.png"), os.path.join(out, "hdhr.png"))
    shutil.copyfile(os.path.join(REPO, "relay", "media-helper.js"), os.path.join(out, "media-helper.js"))

    if a.launcher:
        boot = os.path.join(out, "launcher", "boot-service")
        os.makedirs(boot, exist_ok=True)
        for src, dst in ((("prebuilt", "launcher", "vidaa-app-launcher"), ("launcher", "vidaa-app-launcher")),
                         (("prebuilt", "launcher", "re.vidaa-app-launcher.ipk"), ("launcher", "re.vidaa-app-launcher.ipk")),
                         (("vidaa-app-launcher", "boot-service", "index.js"), ("launcher", "boot-service", "index.js")),
                         (("vidaa-app-launcher", "boot-service", "package.json"), ("launcher", "boot-service", "package.json"))):
            path = os.path.join(a.launcher, *src)
            if not os.path.isfile(path):
                sys.exit("Not found in the vidaa-retro copy: %s" % path)
            shutil.copyfile(path, os.path.join(out, *dst))
        print("  launcher     copied from %s" % a.launcher)

    listing = []
    for folder, _, names in os.walk(out):
        for name in sorted(names):
            if name == "MANIFEST.txt":
                continue
            path = os.path.join(folder, name)
            listing.append("%s  %9d  %s" % (hashlib.sha256(open(path, "rb").read()).hexdigest(), os.path.getsize(path), os.path.relpath(path, out).replace("\\", "/")))
    open(os.path.join(out, "MANIFEST.txt"), "w", newline="\n").write(
        "vidaa-hdhr %s build, %s\n" % ("test (checking tools included: not for handing on)" if a.dev else "release", TODAY) + "\n".join(listing) + "\n")
    print("\n".join("  " + l[66:] for l in listing))

    if not a.zip:
        return
    members = [f for f in ZIP_FILES if os.path.isfile(os.path.join(REPO, f))]
    missing = [f for f in ZIP_FILES if f not in members]
    for folder in ZIP_FOLDERS:
        for base, _, names in os.walk(os.path.join(REPO, folder)):
            members += [os.path.relpath(os.path.join(base, n), REPO).replace("\\", "/") for n in sorted(names)]
    for base, _, names in os.walk(out):
        members += [os.path.relpath(os.path.join(base, n), REPO).replace("\\", "/") for n in sorted(names)]
    members = [m for m in members if m not in NEVER]
    if missing:
        sys.exit("These are meant to be in the zip and are not in the repository yet: %s" % ", ".join(missing))
    bad = 0
    for m in members:
        for what, text in private_finds(os.path.join(REPO, m))[:5]:
            print("PRIVATE? %s holds %s: %s" % (m, what, text))
            bad += 1
    if bad:
        sys.exit("\n%d possible private thing(s) found. Nothing was zipped. Remove them, or correct the search if it is wrong." % bad)
    os.makedirs(os.path.join(REPO, "dist"), exist_ok=True)
    target = os.path.join(REPO, "dist", "vidaa-hdhr-%s.zip" % TODAY)
    with zipfile.ZipFile(target, "w", zipfile.ZIP_DEFLATED) as z:
        for m in members:
            z.write(os.path.join(REPO, m), "vidaa-hdhr/" + m)
    print("\n%s: %d files, %.1f MB. Searched for private things: none found." % (target, len(members), os.path.getsize(target) / 1048576.0))


if __name__ == "__main__":
    main()
