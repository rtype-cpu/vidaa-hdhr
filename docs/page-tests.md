# Testing the page without the remote

Most of what the page does can be checked from a PC, with the real relay, converter and helper running
on the TV and real channels, and nobody holding the remote. This needs a test build
(`make_release.py --dev`, see [building.md](building.md)): a release build leaves out the page's report
of its own state.

## Method

1. Make sure Live TV HDHR is not open on the TV and nobody is watching it.
2. Start the installed relay on the TV and bring its port to the PC through SSH:

       ssh -L 18555:127.0.0.1:18555 root@<tv> 'cd /APPS/hdhr && ./hdhr-relay auto 18555 20 & sleep 1500'

   The relay needs the TV's library path (`LD_LIBRARY_PATH`) as the TV's own programs have it; the
   scripts in `tv/` show how to take it from a running program.
3. Serve a copy of `tile/tvplayer.template.html` from the PC (`python -m http.server`) and open it in a
   browser on the PC. The page talks to `127.0.0.1:18555`, which is now the TV's relay. Its request to
   the launcher fails and is ignored, because the relay is already running; no launcher token is needed.
4. Press "buttons" by sending the page key events with the codes the remote gives, and read what the
   page reports about itself with `GET /pagestate` on the relay.

   | Button | Key code | Button | Key code |
   |---|---|---|---|
   | Red | 403 | OK | 13 |
   | Green | 404 | Left, Up, Right, Down | 37, 38, 39, 40 |
   | Yellow | 405 | Back | 8 |
   | Blue | 406 | Digits 0 to 9 | 48 to 57 |
   | Channel up | 427 | Channel down | 428 |

5. For anything that has to be seen, save a picture from the helper with `tools/shot.py`.
6. When done: close the browser tab, **end the SSH tunnel**, and wait for the relay, converter and helper
   to be gone from the TV (about half a minute). A closed tab can go on calling the relay through the
   tunnel, which keeps the relay alive, so the tunnel has to go first.

The pictures and sound really play on the TV while this runs, behind whatever is on its screen. The
page's storage in the PC browser is separate from the TV's, so favourites and settings changed in a test
do not touch the TV's own.

## Playing a recording in place of a channel

In a test build, writing `<path> <h264|mpeg2>` to `/tmp/hdhr-test-clip` on the TV makes the next channel
start play that recording once, through the whole installed path (page, relay, converter, helper). The
note is removed as it is taken, so the page's retry when the recording ends returns to the real channel.

## Pressing the remote's buttons from a shell

`tools/remote_key.sh`, run on the TV as root, writes key presses to the remote receiver's own input
device, so the TV treats them as the real remote's: `sh remote_key.sh volup`, `sh remote_key.sh 116`
(power). Do not use it while someone is watching.

Power is a toggle, and the TV keeps answering on the network in standby. Read which way it is before
pressing:

```sh
dmesg | grep "last_poweron_state\|MUTE_ACTION" | sed -n '$p'
```

`value: off` or `MUTE_ACTION_MUTE` means standby; `value: on` or `UNMUTE` means the screen is on.

## What this cannot show

- Whether each button of the physical remote reaches the page in the TV's own browser.
- Radio channels, which use the TV's own player; a PC browser has none.
- Anything judged by eye or ear: lip sync, how subtitles look, picture shape on a real 4:3 programme.
