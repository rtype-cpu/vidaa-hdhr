# Live TV HDHR as a native app (alvidaa Lane 4)

The same relay, graphics helper and converter as the web version; the page is replaced by `livetv.c`,
which draws the menus itself in a DirectFB window over the picture. 
Tried on one TV, a Hisense 100U7SAU, in two trials of alvidaa's launcher on 2026-12-22: playing, the menus over the
picture, the guide and logos, and leaving all worked. Installing it: [the main readme](../README.md#the-native-version-for-alvidaas-lane-4).

| File | What it is |
|---|---|
| `livetv.c` | the app: channels, buttons, menus, playing |
| `draw.h`, `json.h` | boxes and lettering; a small JSON reader |
| `tv.h` / `host.h` | the TV's screen and remote / a stand-in on a PC |
| `fetch.c`, `cacert.pem` | brings the guide and logos over HTTPS with the TV's own libcurl; the certificates it trusts |
| `picture.h`, `stb_image.h` | reads the logos |
| `make_font.py`, `fonts/` | bakes the DejaVu lettering into `letters.bin` |
| `try.sh`, `fake_relay.py` | runs the app on Linux against a pretend relay and saves every screen |
| `try_guide.sh`, `fake_fetch.py` | the guide service and logos: working, failing, switched off |
| `try_fetch.sh` | the downloader against real servers |
| `try_leave.sh` | checks leaving, with the real relay |
| `build.py` | makes `dist/livetv-hdhr-<version>.tar.gz` |

Building needs Zig and Pillow, as in [docs/building.md](../docs/building.md), and the converter from `build_converter.py`:

```sh
python native/build.py --converter <ffmpeg>
```

The same input always gives the same package.

Not in this version: the "TV's own player" mode and the
picture preset by programme category. Favourites from the web version are not carried over.

The picture shows through with straight (not premultiplied) colours. `HDHR_PREMULTIPLIED=1` in `app.json`'s
`env` switches how see-through colours are written; `HDHR_TRACE_KEYS=1` logs every button.
Settings are in the app's data folder (`settings.txt`); the log is the launcher's `app-livetv-hdhr.log`.
