# Building from source

Everything is cross-compiled on a PC. The scripts are used on Windows 11; building on Linux or macOS
has not been tried.

## What you need

| | |
|---|---|
| Python 3 | Runs the build scripts and the installer |
| [Zig](https://ziglang.org/) 0.17.1 | The C compiler for every program here, for both the 32-bit and the 64-bit targets |
| A POSIX shell (`bash` or `sh`) | Only for FFmpeg's `configure`. On Windows, the one that comes with Git works |
| FFmpeg 7.1.1 source | Not in this repository. `https://ffmpeg.org/releases/ffmpeg-7.1.1.tar.xz` |

Tell the scripts where Zig is in any one of these ways: `--zig <path>`; the `ZIG` environment variable;
a file `tools/zig.local` holding the path on one line (it is ignored by git, so each PC has its own); or
`zig` on the `PATH`. The compiler wrappers in `tools/` (`tvcc`, `tvcc64`, `tvar`, `tvranlib`, `hostcc`)
look in the same places.

## The three programs

| Program | Built for | From |
|---|---|---|
| `hdhr-relay` | 32-bit ARM hard float, glibc 2.31 (what the TV's own programs use) | `relay/*.c` |
| `tvgpu-helper` | the same; it must be 32-bit because the TV's graphics library is | `src/tvgpu_helper.c`, with the Animation effect's shaders in `src/a4k_shaders.h` |
| `ffmpeg` (the converter) | 64-bit ARM, static, musl. The TV's kernel is 64-bit, and FFmpeg's 64-bit code is faster | FFmpeg 7.1.1 with `src/vf_tvgpu.c`, `src/tvenc.c`, `src/tvpcm.c` added |

## 1. The converter

```sh
python build_converter.py --tarball path/to/ffmpeg-7.1.1.tar.xz
```

or, with the source already unpacked at `vendor/ffmpeg-7.1.1`, just `python build_converter.py`; or
`--fetch` to have it download the archive (`--fetch` itself has not been tried). An archive is checked
against a SHA-256 before it is unpacked.

It then adds this project's three files to the source tree (`enc_patch.py`), runs FFmpeg's `configure`
in `build-converter/` with only the parts Live TV HDHR uses switched on, and compiles and links with
`build.py`, which reads FFmpeg's own Makefiles to find out which files that configuration needs (there
is no `make` on Windows). `configure` takes several minutes on Windows and the compile a few more. The
result is `build-converter/ffmpeg`, under 5 MB.

What is switched on is the `CONFIGURE` list at the top of `build_converter.py`: the transport stream
reader, H.264 and MPEG-2 video, the sound formats broadcasters use, a handful of filters, and this
project's `tvgpu` filter, `h264_tvenc` encoder and `tvpcm` output format. No GPL or non-free parts are
enabled, so the result is under the LGPL, version 2.1 or later.

## 2. The relay, the helper and the page

```sh
python installer/make_release.py
```

compiles the relay and the helper, copies the converter from `build-converter/`, prepares the tile's
page, and puts everything in `prebuilt/`, where the installer looks. By hand, the two compiles are:

```sh
bash tools/tvcc -O2 -Wall -o hdhr-relay relay/*.c
bash tools/tvcc -O2 -Wall -o tvgpu-helper src/tvgpu_helper.c -ldl -lrt -lpthread -lm
```

### Release build and test build

The checking tools (saved pictures, the six-second recording, the timing record, the page's report of
its own state, playing a recording in place of a channel) are for development and are not part of a
release.

| | `make_release.py` | `make_release.py --dev` |
|---|---|---|
| Goes into | `prebuilt/` | `prebuilt-dev/` |
| Relay and helper | compiled without `TVGPU_DEBUG_TOOLS`, stripped | compiled with `-DTVGPU_DEBUG_TOOLS` |
| The page | everything between a `DEBUG-BEGIN` and a `DEBUG-END` mark is cut out | as it is |
| Install with | `python installer/install.py` | `python installer/install.py --from prebuilt-dev` |

`make_release.py --zip` also writes `dist/vidaa-hdhr-<date>.zip`: the installer, these pages and
`prebuilt/`. Add `--launcher <a copy of vidaa-retro>` to put the launcher service in, so that the
installer can set it up on a TV that has none. Before anything is zipped, every file going in is
searched for home network addresses, a user's home folder, e-mail addresses, private keys and anything
that looks like a launcher token; a find stops the zip. The PC-side checking tools (`tools/shot.py`,
`tools/rec.py` and the picture models) are never put in.

## 3. The test programs

Each reader in `relay/` has a test program that runs on the PC against a recording:

```sh
bash tools/hostcc -O2 -Wall -o eit_test tools/eit_test.c relay/eit.c
bash tools/hostcc -O2 -Wall -o subs_test tools/subs_test.c relay/subs.c
bash tools/hostcc -O2 -Wall -o shape_test tools/shape_test.c relay/shape.c
bash tools/hostcc -O2 -Wall -o cc608_test tools/cc608_test.c relay/cc608.c
bash tools/hostcc -O2 -Wall -o psip_test tools/psip_test.c relay/psip.c
```

[now-and-next.md](now-and-next.md), [subtitles.md](subtitles.md), [shape.md](shape.md) and
[captions.md](captions.md) say what to feed them. The control-port client's test tool is built for the
TV ([hdhomerun-control.md](hdhomerun-control.md)).

## The Animation effect's shaders

`src/a4k_shaders.h` holds [Anime4K](https://github.com/bloc97/Anime4K)'s "Restore" and "Upscale x2"
shader passes, small size, in OpenGL ES 3.0 form with the weights unchanged. It is made from Anime4K's
published `.glsl` files by `tools/a4k_convert.py`; those files are not kept in this repository. The
header is in the repository, so building the helper does not need them. Its licence notice is at the top
of the header and in [THIRD-PARTY.md](../THIRD-PARTY.md).

## Checking the result

[page-tests.md](page-tests.md) describes how to exercise the page from a PC, and
[performance.md](performance.md) how to measure what a build costs the TV.
