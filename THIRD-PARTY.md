# Third-party software

The ready-built programs in an installer zip's `prebuilt/` folder are built from the software below.
The first is **not** under this repository's MIT licence, and the graphics helper carries shader
programs from another MIT-licensed project whose notice must travel with it (below).

| Built program | Made from | Version used | Licence | Changes here |
|---|---|---|---|---|
| `prebuilt/ffmpeg` (the converter) | [FFmpeg](https://ffmpeg.org/) | release 7.1.1 (`ffmpeg-7.1.1.tar.xz`, SHA-256 `733984395e0dbbe5c046abda2dc49a5544e7e0e1e2366bba849222ae9e3a03b1`) | LGPL, version 2.1 or later (no GPL or non-free parts are enabled) | three files added and registered by `enc_patch.py`: `src/vf_tvgpu.c`, `src/tvenc.c`, `src/tvpcm.c`. Nothing else in FFmpeg is changed |
| (inside `ffmpeg`) | [musl](https://musl.libc.org/) C library, as carried by Zig | Zig 0.17.1 | MIT | none |
| (inside all three programs) | Small support routines from [Zig](https://ziglang.org/)'s compiler library, added by the compiler | Zig 0.17.1 | MIT | none |
| `prebuilt/hdhr-relay`, `prebuilt/tvgpu-helper` | This project's own programs | | MIT | |
| (inside `tvgpu-helper`, and `src/a4k_shaders.h` in the source) | [Anime4K](https://github.com/bloc97/Anime4K) by bloc97: the "Restore (S)" and "Upscale x2 (S)" shader passes, used by the Animation picture effect | as published in that repository; the original `.glsl` files are not kept here | MIT, "Copyright (c) 2019-2021 bloc97" | rewritten from mpv's shader form into OpenGL ES 3.0 by `tools/a4k_convert.py`, with each neighbouring point read once and the sums done at half precision for speed; the networks' weights are unchanged |
| `prebuilt/launcher/` (only in a zip made with `--launcher`) | The launcher service of [vidaa-retro](https://github.com/rtype-cpu/vidaa-retro) | as in that project's `prebuilt/launcher/` | MIT | none |

Also used:

- **Zig** as the compiler. The relay and the graphics helper link at run time against the TV's own
  system libraries (glibc, DirectFB, ALSA, ARM's Mali driver, MediaTek's `libmi.so`); none of those
  are included or copied.
- **Silicondust's HDHomeRun** is reached only through the addresses and the discovery request its
  maker documents. No Silicondust code is included.

## Where the licence texts are

So that an installer zip carries what each licence asks to travel with the built programs:

| | |
|---|---|
| [licenses/LGPL-2.1.txt](licenses/LGPL-2.1.txt) | The GNU Lesser General Public License, version 2.1, as shipped with FFmpeg: the converter's licence |
| [licenses/musl-COPYRIGHT.txt](licenses/musl-COPYRIGHT.txt) | musl's copyright notice and MIT licence: the C library linked into the converter |
| [licenses/Zig-LICENSE.txt](licenses/Zig-LICENSE.txt) | Zig's MIT licence: the built programs contain small routines from Zig's compiler support library |
| Below | Anime4K's notice |
| [LICENSE](LICENSE) | This project's own MIT licence |

## Anime4K's notice

Anime4K's MIT licence asks that its copyright notice and permission notice go with every copy. The full
text is at the top of `src/a4k_shaders.h`, and is repeated here so that an installer zip, which holds
the built helper and not the source, carries it too:

```
MIT License

Copyright (c) 2019-2021 bloc97
All rights reserved.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## The LGPL and the converter

The converter is FFmpeg linked into one static program. If you pass it on, the LGPL asks you to make
the matching source available and to let the recipient rebuild it with a changed FFmpeg. This
repository is that: the FFmpeg release named above, the three added files in `src/`, the exact
`configure` options in `build_converter.py`, and the scripts that build it
([docs/building.md](docs/building.md)). Building it again from those gives a program that takes the
place of `prebuilt/ffmpeg`, which the installer copies to `/APPS/hdhr/ffmpeg` on the TV.

The configuration the built program reports about itself (`ffmpeg -version`) is the same list.

## The native app (`native/`)

- **DejaVu fonts**: the lettering in `letters.bin` is drawn from them. Licence: `native/fonts/DejaVu-LICENSE`.
- **`native/directfb.h`** and the way the window is opened come from alvidaa's native-app-starter example
  (https://github.com/carteakey/alvidaa, MIT). Licence: `native/ALVIDAA-LICENSE`.
- **`native/stb_image.h`** by Sean Barrett and others reads the channel logos. Public domain or MIT, as stated at its end.
- **`native/cacert.pem`** is Mozilla's list of certificate authorities, unchanged from the Python package certifi
  2026.11.20 (https://github.com/certifi/python-certifi). Mozilla Public License 2.0: https://mozilla.org/MPL/2.0/.
