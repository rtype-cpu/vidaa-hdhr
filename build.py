"""Compiles and links FFmpeg for the TV without `make` (Windows has none).

build_converter.py runs everything in the right order and is the command to use. This script is the
last step: FFmpeg's own `configure` must already have been run in the build folder (it writes
config.h, ffbuild/config.mak and the lists of enabled parts). It then reads FFmpeg's own Makefiles to
learn which source files that configuration needs, compiles them with Zig, and links the program.

    python build.py --src vendor/ffmpeg-7.1.1 --out build-converter [--jobs 8] [--only libavcodec/h264dec.c]

The converter is a 64-bit static program (the TV's kernel is 64-bit, though its own programs are 32-bit).
--arm32 builds a 32-bit one against the TV's C library instead, and --tool ffplay builds FFmpeg's player
in place of the converter, which needs SDL2 for the TV (--sdl <prefix of sdl2-vidaa>). Live TV does not
use that player.
"""
import argparse, concurrent.futures, os, re, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__)).replace("\\", "/")
LIBS = ["libavutil", "libswresample", "libswscale", "libavcodec", "libavformat", "libavfilter", "libavdevice"]


def find_zig(given):
    """The Zig compiler: --zig, then $ZIG, then the one line in tools/zig.local, then `zig` on the PATH."""
    local = HERE + "/tools/zig.local"
    for candidate in (given, os.environ.get("ZIG"), open(local).read().strip() if os.path.isfile(local) else None, shutil.which("zig")):
        if candidate and (os.path.isfile(candidate) or shutil.which(candidate)):
            return candidate
    sys.exit("The Zig compiler was not found. Give it with --zig, set ZIG, or put its path in tools/zig.local.")


a = argparse.ArgumentParser()
a.add_argument("--jobs", type=int, default=8)
a.add_argument("--only")
a.add_argument("--src", default="vendor/ffmpeg-7.1.1", help="the FFmpeg source tree (after enc_patch.py)")
a.add_argument("--out", default="build-converter", help="build folder that configure was run in")
a.add_argument("--tool", default="ffmpeg", choices=["ffplay", "ffmpeg"], help="which program to link")
a.add_argument("--arm32", action="store_true", help="32-bit build against the TV's C library, instead of the 64-bit static one")
a.add_argument("--zig", default=None)
a.add_argument("--sdl", default=os.environ.get("SDL2_VIDAA_PREFIX", ""), help="prefix of an sdl2-vidaa build (ffplay only)")
args = a.parse_args()
SRC = os.path.abspath(args.src).replace("\\", "/")
OUT = os.path.abspath(args.out).replace("\\", "/")
SDL = args.sdl.replace("\\", "/")
ZIG = find_zig(args.zig)
args.arm64 = not args.arm32
CC = [ZIG, "cc", "-target", "aarch64-linux-musl", "-mcpu=cortex_a73"] if args.arm64 else [ZIG, "cc", "-target", "arm-linux-gnueabihf.2.31", "-mcpu=cortex_a73"]
if args.tool == "ffplay" and not SDL:
    sys.exit("ffplay needs SDL2 for the TV: give --sdl <prefix of an sdl2-vidaa build>.")


class Mk:
    """Just enough of make: variable assignments, includes and ifdef/ifndef. Rules are skipped."""

    def __init__(self):
        self.v = {}

    def expand(self, s, depth=0):
        if depth > 40:
            return ""
        def sub(m):
            name = self.expand(m.group(1), depth + 1)
            if name.startswith(("wildcard", "shell", "foreach", "call", "if ", "filter", "patsubst", "addprefix", "sort", "subst", "eval")):
                return ""
            if ":" in name and "=" in name:                      # $(VAR:a=b)
                var, rule = name.split(":", 1)
                old, new = rule.split("=", 1)
                words = self.expand(self.v.get(var, ""), depth + 1).split()
                return " ".join(w[:-len(old)] + new if old and w.endswith(old) else w for w in words)
            return self.expand(self.v.get(name, ""), depth + 1)
        prev = None
        while prev != s:
            prev = s
            s = re.sub(r"\$\(([^()$]*)\)", sub, s)
        return s

    def read(self, path, optional=False):
        if not os.path.exists(path):
            if optional:
                return
            sys.exit("missing " + path)
        lines, cur = [], ""
        for raw in open(path, encoding="utf-8", errors="replace").read().split("\n"):
            if raw.endswith("\\"):
                cur += raw[:-1] + " "
                continue
            lines.append(cur + raw)
            cur = ""
        skip = []                                                 # stack of "this block is off"
        for line in lines:
            if line.startswith("\t"):
                continue
            line = line.split("#", 1)[0].rstrip()
            s = line.strip()
            if not s:
                continue
            word = s.split()[0]
            if word in ("ifdef", "ifndef"):
                defined = bool(self.expand(self.v.get(self.expand(s.split(None, 1)[1]), "")).strip())
                skip.append(defined != (word == "ifdef"))
                continue
            if word in ("ifeq", "ifneq"):
                m = re.match(r"\((.*?),(.*)\)$", s.split(None, 1)[1].strip())
                same = m is not None and self.expand(m.group(1)).strip() == self.expand(m.group(2)).strip()
                skip.append(same != (word == "ifeq"))
                continue
            if word == "else":
                if skip:
                    skip[-1] = not skip[-1]
                continue
            if word == "endif":
                if skip:
                    skip.pop()
                continue
            if any(skip):
                continue
            if word in ("include", "-include"):
                for p in self.expand(s.split(None, 1)[1]).split():
                    self.read(p, optional=True)
                continue
            m = re.match(r"([^:=+?\s]+)\s*(\+=|:=|\?=|=)\s*(.*)$", s)
            if not m:
                continue
            name, op, val = self.expand(m.group(1)), m.group(2), m.group(3)
            if op == "+=":
                self.v[name] = (self.v.get(name, "") + " " + val).strip()
            elif op == "?=":
                self.v.setdefault(name, val)
            elif op == ":=":
                self.v[name] = self.expand(val)
            else:
                self.v[name] = val


def config():
    m = Mk()
    m.v["SRC_PATH"] = SRC
    m.read(OUT + "/ffbuild/config.mak")
    m.v["SRC_PATH"] = SRC
    return m


def objects(lib):
    m = config()
    m.v["SUBDIR"] = lib + "/"
    m.read("%s/%s/Makefile" % (SRC, lib))
    arch = m.expand("$(ARCH)").strip()
    m.read("%s/%s/%s/Makefile" % (SRC, lib, arch), optional=True)
    intr = m.expand("$(INTRINSICS)").strip()
    if intr:
        m.read("%s/%s/%s/Makefile" % (SRC, lib, intr), optional=True)
    m.read(SRC + "/ffbuild/arch.mak")
    words = m.expand("$(OBJS) $(OBJS-yes) $(STLIBOBJS) $(STLIBOBJS-yes)").split()
    seen, out = set(), []
    for w in words:
        if w.endswith(".o") and w not in seen:
            seen.add(w)
            out.append(w)
    return out


def source_for(lib, obj):
    for base in (SRC, OUT):
        for ext in (".c", ".S"):
            p = "%s/%s/%s%s" % (base, lib, obj[:-2], ext)
            if os.path.exists(p):
                return p
    return None


cfg = config()
CFLAGS = cfg.expand("$(CPPFLAGS) $(CFLAGS)").split()
ASFLAGS = cfg.expand("$(CPPFLAGS) $(ASFLAGS)").split()
INC = ["-I" + OUT, "-I" + SRC, "-DHAVE_AV_CONFIG_H"]

# ffversion.h is normally written by make
ver = OUT + "/libavutil/ffversion.h"
if not os.path.exists(ver):
    os.makedirs(os.path.dirname(ver), exist_ok=True)
    v = open(SRC + "/RELEASE").read().strip()
    open(ver, "w", newline="\n").write("#ifndef AVUTIL_FFVERSION_H\n#define AVUTIL_FFVERSION_H\n#define FFMPEG_VERSION \"%s-tv\"\n#endif\n" % v)

jobs = []       # (source, object, extra flags)
libobjs = {}
for lib in LIBS:
    if cfg.expand("$(CONFIG_%s)" % lib[3:].upper()).strip() != "yes":
        continue
    libobjs[lib] = []
    wanted = objects(lib)
    # h2645_sei.c calls into this file even when no decoder that lists it (HEVC) is enabled
    if lib == "libavcodec" and "h2645_sei.o" in wanted and "aom_film_grain.o" not in wanted:
        wanted.append("aom_film_grain.o")
    for o in wanted:
        src = source_for(lib, o)
        if not src:
            sys.exit("no source found for %s/%s" % (lib, o))
        obj = "%s/%s/%s" % (OUT, lib, o)
        libobjs[lib].append(obj)
        # a file in a sub-folder (libavcodec/hevc/...) includes its library's headers by bare name
        extra = ["-I%s/%s" % (SRC, lib), "-I%s/%s" % (OUT, lib)] if "/" in o else []
        jobs.append((src, obj, ["-DBUILDING_" + lib[3:]] + extra))
tool_objs = []
TOOL_SOURCES = {
    "ffplay": ("ffplay", "ffplay_renderer", "cmdutils", "opt_common"),
    "ffmpeg": ("ffmpeg", "ffmpeg_dec", "ffmpeg_demux", "ffmpeg_enc", "ffmpeg_filter", "ffmpeg_hw", "ffmpeg_mux", "ffmpeg_mux_init",
               "ffmpeg_opt", "ffmpeg_sched", "objpool", "sync_queue", "thread_queue", "cmdutils", "opt_common"),
}
for name in TOOL_SOURCES[args.tool]:
    obj = "%s/fftools/%s.o" % (OUT, name)
    tool_objs.append(obj)
    # the ffmpeg tool's sources expect make to have put the codec descriptions header in reach
    more = ["-include", SRC + "/libavcodec/codec_desc.h", "-include", SRC + "/libavcodec/version.h"] if args.tool == "ffmpeg" else []
    sdl_inc = ["-I" + SDL + "/include/SDL2"] if args.tool == "ffplay" else []
    jobs.append(("%s/fftools/%s.c" % (SRC, name), obj, sdl_inc + ["-D_REENTRANT", "-I" + SRC + "/fftools"] + more))

if args.only:
    jobs = [j for j in jobs if j[0].endswith(args.only)]
    if not jobs:
        sys.exit("not in the build: " + args.only)


def compile_one(job):
    src, obj, extra = job
    if not args.only and os.path.exists(obj) and os.path.getmtime(obj) > os.path.getmtime(src):
        return src, 0, ""
    os.makedirs(os.path.dirname(obj), exist_ok=True)
    flags = ASFLAGS if src.endswith(".S") else CFLAGS
    # the prefix maps keep this PC's folder names out of the program (FFmpeg's messages name their source file)
    maps = ["-ffile-prefix-map=%s=ffmpeg" % SRC, "-ffile-prefix-map=%s=build" % OUT]
    r = subprocess.run(CC + maps + INC + flags + extra + ["-c", src, "-o", obj], capture_output=True, text=True)
    return src, r.returncode, r.stderr


print("%d files in the build" % len(jobs))
failed = []
with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
    for src, rc, err in pool.map(compile_one, jobs):
        if rc:
            failed.append(src)
            print("FAILED %s\n%s" % (src[len(SRC) + 1:], "\n".join(err.strip().splitlines()[:14])))
print("%d compiled, %d failed" % (len(jobs) - len(failed), len(failed)))
if failed or args.only:
    sys.exit(1 if failed else 0)

exe = OUT + "/" + args.tool
rsp = OUT + "/link.rsp"
order = ["libavdevice", "libavfilter", "libavformat", "libavcodec", "libswresample", "libswscale", "libavutil"]
with open(rsp, "w", newline="\n") as f:
    for o in tool_objs + [o for lib in order for o in libobjs.get(lib, [])]:
        f.write('"%s"\n' % o)
sdl = [SDL + "/lib/libSDL2.a"] if args.tool == "ffplay" else []
last = ["-static", "-s", "-lm"] if args.arm64 else ["-s", "-lm", "-ldl", "-lpthread", "-lrt"]
r = subprocess.run(CC + ["@" + rsp] + sdl + ["-o", exe] + last, capture_output=True, text=True)
if r.returncode:
    print("\n".join(r.stderr.strip().splitlines()[:40]))
    sys.exit("link failed")
print("built %s (%d bytes)" % (exe, os.path.getsize(exe)))
