#!/usr/bin/env python3
"""Builds the converter: FFmpeg 7.1.1 with this project's three additions, as one 64-bit static program
for the TV. One command, from a clean checkout:

    python build_converter.py

The result is build-converter/ffmpeg. What it does:
  1. finds the FFmpeg source: --ffmpeg <folder>, or vendor/ffmpeg-7.1.1. The source is not part of this
     repository. If it is not there the script says where to get it, and fetches it only if --fetch is given
     (https://ffmpeg.org/releases/ffmpeg-7.1.1.tar.xz, checked against the size and SHA-256 below);
  2. adds our files to it (enc_patch.py): the `tvgpu` filter, the `h264_tvenc` encoder, the `tvpcm` format;
  3. runs FFmpeg's own `configure` in build-converter/ with only the parts Live TV HDHR uses switched on;
  4. compiles and links (build.py, which needs no `make`: Windows has none).

Needs: Python 3, the Zig compiler (0.17.1 was used; --zig, $ZIG, tools/zig.local or the PATH), and a
POSIX shell for `configure` (`bash` or `sh` on the PATH; on Windows the one that comes with Git works).
`configure` takes several minutes on Windows, the compile a few more. Tested on Windows only.

A second run skips `configure` if build-converter/ already has its results (--reconfigure runs it again).
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
VERSION = "7.1.1"
URL = "https://ffmpeg.org/releases/ffmpeg-%s.tar.xz" % VERSION
TARBALL_SHA256 = "733984395e0dbbe5c046abda2dc49a5544e7e0e1e2366bba849222ae9e3a03b1"

# Only what Live TV HDHR uses. The lists matter: everything else is left out of the program.
CONFIGURE = [
    "--enable-cross-compile", "--arch=aarch64", "--target-os=linux",
    "--cc=../tools/tvcc64", "--ar=../tools/tvar", "--ranlib=../tools/tvranlib", "--host-cc=../tools/hostcc",
    "--disable-everything", "--disable-autodetect", "--disable-doc", "--disable-debug", "--disable-programs",
    "--enable-static", "--disable-shared", "--enable-pthreads", "--enable-neon", "--enable-network",
    "--enable-protocol=http,tcp,file,pipe",
    "--enable-demuxer=mpegts",
    "--enable-muxer=mpegts,tvpcm",
    "--enable-parser=h264,mpegvideo,ac3,aac,aac_latm,mpegaudio",
    "--enable-decoder=h264,mpeg2video,mpeg1video,ac3,eac3,aac,aac_latm,mp2,mp3",
    "--enable-encoder=mpeg2video,mpeg4,h264_tvenc,pcm_s16le",
    "--enable-bsf=h264_mp4toannexb,null",
    "--enable-filter=yadif,bwdif,w3fdif,scale,format,aresample,aformat,null,anull,crop,fps,setpts,asetpts,unsharp,setsar,setdar,setfield,cas,tvgpu",
    "--enable-swscale", "--enable-swresample", "--enable-avfilter",
    "--extra-cflags=-O2", "--extra-ldflags=-static",
]


def sha256_of(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def unpack(tarball, vendor):
    import tarfile
    print("Unpacking %s ..." % tarball)
    os.makedirs(vendor, exist_ok=True)
    with tarfile.open(tarball, "r:xz") as t:
        for m in t.getmembers():                # nothing may land outside vendor/
            if m.name.startswith(("/", "\\")) or ".." in m.name.replace("\\", "/").split("/") or m.issym() or m.islnk():
                continue
            t.extract(m, vendor, filter="data") if hasattr(tarfile, "data_filter") else t.extract(m, vendor)


def main():
    p = argparse.ArgumentParser(description="Builds Live TV HDHR's converter (FFmpeg with this project's additions).")
    p.add_argument("--ffmpeg", default=None, help="an unpacked FFmpeg %s source folder (default: vendor/ffmpeg-%s)" % (VERSION, VERSION))
    p.add_argument("--tarball", default=None, help="an ffmpeg-%s.tar.xz you already have: it is checked and unpacked into vendor/" % VERSION)
    p.add_argument("--fetch", action="store_true", help="download the source from ffmpeg.org if it is not there")
    p.add_argument("--zig", default=None)
    p.add_argument("--jobs", type=int, default=8)
    p.add_argument("--reconfigure", action="store_true", help="run configure again even if the build folder has its results")
    a = p.parse_args()

    vendor = os.path.join(HERE, "vendor")
    src = os.path.abspath(a.ffmpeg) if a.ffmpeg else os.path.join(vendor, "ffmpeg-" + VERSION)
    if not os.path.isfile(os.path.join(src, "configure")):
        tarball = a.tarball
        if not tarball and a.fetch:
            import urllib.request
            os.makedirs(os.path.join(HERE, "download"), exist_ok=True)
            tarball = os.path.join(HERE, "download", "ffmpeg-%s.tar.xz" % VERSION)
            if not os.path.isfile(tarball):
                print("Fetching %s ..." % URL)
                urllib.request.urlretrieve(URL, tarball)
        if not tarball:
            sys.exit("The FFmpeg source is not at %s.\nIt is not part of this repository. Get %s and either unpack it there,\n"
                     "give it with --tarball, or run this again with --fetch to have it downloaded." % (src, URL))
        got = sha256_of(tarball)
        if got != TARBALL_SHA256:
            sys.exit("%s is not the file expected (SHA-256 %s, wanted %s). Nothing was unpacked." % (tarball, got, TARBALL_SHA256))
        unpack(tarball, vendor)
        src = os.path.join(vendor, "ffmpeg-" + VERSION)
    release = open(os.path.join(src, "RELEASE")).read().strip() if os.path.isfile(os.path.join(src, "RELEASE")) else "?"
    if release != VERSION:
        print("NOTE: this source says it is FFmpeg %s; the additions were written against %s." % (release, VERSION))

    print("== 1. our additions into the FFmpeg source ==")
    r = subprocess.run([sys.executable, os.path.join(HERE, "enc_patch.py"), src])
    if r.returncode:
        sys.exit("enc_patch.py failed")

    out = os.path.join(HERE, "build-converter")
    os.makedirs(out, exist_ok=True)
    if a.reconfigure or not os.path.isfile(os.path.join(out, "ffbuild", "config.mak")):
        print("== 2. configure (several minutes on Windows) ==")
        shell = shutil.which("bash") or shutil.which("sh")
        if not shell:
            sys.exit("FFmpeg's configure needs a POSIX shell: no `bash` or `sh` was found on the PATH.")
        env = dict(os.environ)
        if a.zig:
            env["ZIG"] = a.zig
        # a relative path to configure keeps this PC's folders out of what the program reports about itself
        rel = os.path.relpath(os.path.join(src, "configure"), out).replace("\\", "/")
        with open(os.path.join(out, "configure.out"), "w") as log:
            r = subprocess.run([shell, rel] + CONFIGURE, cwd=out, env=env, stdout=log, stderr=subprocess.STDOUT)
        if r.returncode or not os.path.isfile(os.path.join(out, "ffbuild", "config.mak")):
            tail = open(os.path.join(out, "configure.out"), errors="replace").read().strip().splitlines()[-12:]
            sys.exit("configure failed. The end of build-converter/configure.out:\n" + "\n".join(tail) +
                     "\n(more in build-converter/ffbuild/config.log)")
    else:
        print("== 2. configure: already done in build-converter/ (use --reconfigure to run it again) ==")

    print("== 3. compile and link ==")
    cmd = [sys.executable, os.path.join(HERE, "build.py"), "--src", src, "--out", out, "--tool", "ffmpeg", "--jobs", str(a.jobs)]
    if a.zig:
        cmd += ["--zig", a.zig]
    r = subprocess.run(cmd)
    if r.returncode:
        sys.exit("the build failed")
    exe = os.path.join(out, "ffmpeg")
    print("\nThe converter is %s (%d bytes, SHA-256 %s)." % (exe, os.path.getsize(exe), sha256_of(exe)))
    print("Next: python installer/make_release.py   (it copies this into the files the installer uses)")


if __name__ == "__main__":
    main()
