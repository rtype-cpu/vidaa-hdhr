# Security: what installing this means for your TV

Plainly, so that you can decide.

## Everything runs as root

The three programs are started as root. That is what a rooted TV gives, and they need it to reach the
hardware decoder, the video plane and the sound. So:

- Only install builds you trust. The ready-built programs in the installer zip are what was tested;
  what they are made from is listed in [THIRD-PARTY.md](THIRD-PARTY.md), and every one can be rebuilt
  from this repository ([docs/building.md](docs/building.md)).
- The converter reads whatever the HDHomeRun sends, and the relay reads the HDHomeRun's answers. A
  device on your home network pretending to be an HDHomeRun, and reaching a bug in FFmpeg or the relay,
  would be running as root on the TV. This is a home-network program: do not use it on a network you
  do not trust.

## The relay

`hdhr-relay` runs only while the Live TV HDHR page is open, and ends ten seconds after the page stops
calling it.

- It listens on the TV's own loopback address only (`127.0.0.1:18555`). Nothing on your network can
  reach it; only something running on the TV can.
- It answers any page on the TV that asks, without a token. What a caller can do: read the channel
  list and tuner status, and start and stop a channel.
- While it runs, the relay itself turns off one of the TV's picture-processing switches (film
  detection, which combs video on this TV) and turns it back on when Live TV HDHR is left.
- A test build (not a release) has a few more things: a `/chip/` address that
  passes one-line commands to the video chip's two debug nodes, for picture experiments; a
  `/pagestate` address that keeps what the page says it is showing; and a note file that makes the
  next channel start play a recording instead. A release build contains none of them.
- To find the HDHomeRun it sends a small request to everyone on the home network (UDP port 65001), the
  way Silicondust's own programs do. If nothing answers, it sends the same request to each address of
  the TV's own network in turn (home-sized networks only, up to about a thousand addresses). It
  remembers the address that answered in `/APPS/hdhr/hdhomerun.addr`.
- While a channel plays it asks the HDHomeRun, on its control port (TCP 65001), to pass the
  broadcaster's programme information in the stream being watched, and puts a lock of its own on that
  tuner so that another device's request is given a different tuner. The lock is released when the
  channel stops; left behind by an unclean stop, the HDHomeRun drops it by itself after about half a
  minute.
- Nothing above leaves the home network. The exceptions are the page's own: by default it asks
  Silicondust's guide service on the internet for the programme guide, sending it the HDHomeRun's own
  access code, and loads the channel logos that answer names from Silicondust's picture server. A
  settings row keeps both to the broadcast instead (README, "What it asks of the internet").

## The native version (alvidaa's Lane 4)

The package runs as root too (`"runAs": "root"`), for the same reasons, and uses the same relay, with the same
limits as above. What differs:

- alvidaa's launcher starts it; the launcher service below is not used, and no token is involved.
- It keeps its settings, the HDHomeRun's address, the latest guide and the logos in
  `/APPS/alvidaa/app-data/livetv-hdhr/`.
- The guide and logos are brought by a small program, `hdhr-fetch`, with the TV's own libcurl. It only uses https
  and always checks the server's certificate, against Mozilla's list, which comes in the package. The same settings
  row turns this off. The logos, pictures from the internet, are read by
  [stb_image](https://github.com/nothings/stb) inside the program that runs as root.
- If its programs are not marked as executable after installing, its start script marks them.

## The launcher service

The Home-screen tile works through `vidaa-app-launcher`, from the
[vidaa-retro](https://github.com/rtype-cpu/vidaa-retro) project: a small service that runs as root on
the TV all the time. The installer uses the one on the TV, or installs it if there is none. What
limits it:

- It listens on the TV's own loopback address only (`127.0.0.1:8008`).
- A request can only choose one entry from a fixed list on the TV (`/APPS/launcher/allowlist`). The
  program and its arguments come from that list, never from the request. Live TV HDHR adds one line to it.
- It only starts files named `Launcher-*` in `/APPS/launcher/bin` that belong to root.
- A request must carry the TV's token, made at random for each TV and stored in `/APPS/launcher/token`,
  readable by root only.

What does not limit it: **the token is also inside the tile's page**, in a file under `/var/local`. The
token stops accidental and casual launches. It is not strong protection against something already
running on the TV. The worst a holder of the token can do is start one of the listed programs.

vidaa-retro's own SECURITY page describes the launcher in full, including what it does with a game
controller.

## What the installer does with your key

It passes the path of your key file to `ssh` or `plink`. It reads the first line of the file to tell
which of the two to use, and nothing more. It stores the path, never the key, in
`.vidaa-hdhr-installer.json` in your home folder.

## SELinux

Left as it is. Nothing here turns it off or changes its rules; the programs run from `/APPS`, where the
TV allows programs to run.
