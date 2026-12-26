# vidaa-hdhr

**Live TV from an HDHomeRun on a rooted Hisense VIDAA TV.** A Home-screen tile that plays free-to-air
channels from a Silicondust HDHomeRun network tuner, for a TV with no aerial socket nearby.
The tile is called **Live TV HDHR**, so that it is not taken for the TV's own Live TV. (Up to version
0.1.4 it was called "Live TV"; installing a newer version over it renames the tile.)

There are two versions: the **web version**, a tile on the TV's Home screen (most of this page), and a
**native version** for alvidaa's Lane 4 launcher, which draws its own menus and is installed by alvidaa's tools
([below](#the-native-version-for-alvidaas-lane-4)).

> **You need a TV that is already rooted.** This project does not root a TV and does not explain how.
> Root access comes from [alvidaa](https://github.com/carteakey/alvidaa): start there, and come back
> when you can log in to your TV as root over SSH.
>
> **Not affiliated with Hisense or VIDAA.** This is an independent hobby project. It is not made,
> endorsed or supported by Hisense, VIDAA, MediaTek or Silicondust, and running it is outside what the
> TV's maker supports.

## Why does this exist

The HDHomeRun has been around for many years, and so has VIDAA, yet at the time of writing there is
still no HDHomeRun app for VIDAA TVs. The TV's own media player finds the HDHomeRun on the network but
shows nothing on it, so there is no way to choose a channel, let alone watch one.

This project started with a TV on a wall with no aerial socket nearby and an HDHomeRun already on the
home network. The only way to watch free-to-air TV on it was to build the missing app.

By default the pictures do not go through the TV's own media player. They are decoded by the TV's
hardware decoder, deinterlaced and scaled on its graphics chip, and put straight onto its video plane,
with the sound played and kept in step by the project's own program. Where that is not possible, the
TV's own player can be used instead, with the TV treating each channel as a broadcast.

## What it looks like

| | |
|---|---|
| ![The channel list, with logos and what is on now](docs/images/channel-list.jpg) | ![The guide for one channel](docs/images/guide.jpg) |
| The channel list: logos, what is on now, a green dot on the channel being watched | The guide for a channel, about half a day ahead |
| ![The settings panel](docs/images/settings.jpg) | ![The help screen with the button list](docs/images/help.jpg) |
| The settings panel | The help screen |

<sub>The whale is a stand-in for the broadcast, not a real programme. Photo: NOAA, public domain, via
[Wikimedia Commons](https://commons.wikimedia.org/wiki/File:HIHWNMS_Breaching_humpback_Whale_(48783306271).jpg).</sub>

## Tested on

One TV and one tuner so far:

- **TV:** Hisense 100U7 series (model 100U7SAU), firmware V02.09.50U.Q0311
- **Processor:** MediaTek MT9655 family (the TV reports MT5896; its packages are labelled mtk9655),
  four Cortex-A73 cores
- **Graphics chip:** ARM Mali-G57, through the TV's own `libmali.so` (OpenGL ES 3)
- **Tuner:** HDHomeRun CONNECT QUATRO (HDHR5-4DT), DVB-T firmware
- **Home screen:** alvidaa's own Home in place of the stock one

**Other TVs need testing.** Everything here depends on parts of this processor family's firmware: the
hardware video decoder, the maker's display interface and the Mali driver. A Hisense VIDAA TV with the
same or a similar MediaTek processor and a Mali graphics chip may well work; nobody has tried one. The
installer's check (`--check-only`) looks for each part and changes nothing, so it is a safe first step
on another model. Reports of what it says, on any TV, are welcome.

## Highlights

- **Two ways to show the picture.** By default every channel is decoded by the TV's hardware decoder
  and shown directly on the video plane, so the TV's own volume bar and menus still appear over it as
  usual. On a TV where that does not work, the TV's own player can be used instead, told to treat each
  channel as a broadcast and not as a video file.
- **Light.** The whole TV runs at about 21% of its processor on a standard-definition channel and 23 to
  28% on a high-definition one, where the Home screen alone is 14%.
  [The figures](docs/performance.md).
- **50 and 60.** The picture rate and size are taken from the broadcast: 25-a-second (PAL-country) and
  29.97-a-second (North American) broadcasts are both handled, each interlaced frame becoming two
  full pictures and the display told 50 or 59.94 to match. [More](docs/sixty.md).
- **Standard definition done properly.** Interlaced SD channels are deinterlaced on the graphics chip
  and scaled to 1920x1080, with an optional clean-up and sharpening effect on the Green button.
- **Optional Anime4K scaler for SD.** A second effect on the Green button, for cartoons and animation:
  [Anime4K](https://github.com/bloc97/Anime4K)'s restore and upscale networks run as shaders on the
  TV's graphics chip, in real time.
- **Nothing to set up.** The TV finds the HDHomeRun on the home network by itself and uses the
  HDHomeRun's own channel list. With more than one HDHomeRun, the settings panel chooses between them.
- **A channel list that shows what is on**: every channel with its logo and the programme on now,
  filtered by All, Favourites, HD, SD or Radio.
- **A programme guide for each channel**, about half a day ahead, from the channel list:
  Silicondust's guide service first, the broadcast's own schedule when that gives nothing, now and
  next when that gives nothing either.
  Without the service the list and guide still work from the broadcast, only plainer.
- **What is on, and subtitles, from the broadcast itself.** Now and next are read out of the very
  channel being watched: no second tuner is borrowed for it. Teletext subtitles are drawn over the
  picture in the broadcaster's colours.
- **Rides out poor reception.** Damaged packets are left out, sound is faded around a gap rather than
  cut, sound from a stretch where packets were lost is replaced by a moment of silence rather than
  played as a pop, and if pictures fall behind the sound the player takes a half-second pause to put
  them right. The Blue button says in a word how the channel is being received, counting what is
  actually lost on the way and not only the tuner's signal figures.
- **An installer that looks before it touches.** It checks the TV, asks before each change, keeps what
  it replaces, and can take everything off again.

## Quick start

1. **Have a rooted TV.** Your Hisense VIDAA TV must already be rooted with root SSH working: see
   [alvidaa](https://github.com/carteakey/alvidaa). It also needs a way to start a program from a
   Home tile; the installer sets up the launcher from
   [vidaa-retro](https://github.com/rtype-cpu/vidaa-retro) for that unless the TV has it already
   ("What it needs" below).
2. **Have an HDHomeRun** on the same home network, with a channel scan already done from its own web
   page.
3. **Get the installer zip** from this repository's Releases page onto a PC with Python 3, and
   unpack it. (Or build everything yourself: [docs/building.md](docs/building.md).)
4. **Install it**, one of two ways:

   **Option 1: run the installer yourself.** On Windows, double-click `install.bat`. Anywhere:
   ```sh
   python installer/install.py
   ```
   It asks for the TV's address and your SSH key, checks whether the TV can run Live TV HDHR, and then asks
   before each step. `--uninstall` (or `uninstall.bat`) takes it all off again.

   **Option 2: have an AI assistant do it with you.** If you use an AI coding assistant that can run
   commands on your PC (Claude Code and the like), open it in the unpacked folder and tell it:
   ```text
   Read installer/AI-INSTALL.md and follow it to install Live TV HDHR on my TV.
   ```
   [installer/AI-INSTALL.md](installer/AI-INSTALL.md) tells the assistant what to ask you, which steps
   to take and what it must never do.
5. **Watch.** Open the Live TV HDHR tile.

Not sure about your TV? `python installer/install.py --check-only` only looks: it copies nothing and
starts nothing.

> **Use at your own risk.** This needs a TV you have already rooted and can reach over SSH. It depends
> on undocumented parts of one firmware version; a firmware update could break it, and another model
> may not have the same parts at all. The installer's check is there to say so before anything is
> changed, and `--uninstall` puts the TV back as it was.

## Using it

| Button | What it does |
|---|---|
| Channel up / down | Next or previous channel |
| Up / Down | Open the channel list |
| Number buttons | Go to a channel (press OK, or wait) |
| Left | Back to the channel you were on before |
| OK | Channel list (there: Yellow marks a favourite, Green shows All, Favourites, HD, SD or Radio, Right what is on later) |
| Right | Settings (subtitles and the sound track are chosen there) |
| Green | Standard-definition picture effect: off, standard, or animation (Anime4K), in the Direct picture mode. In the TV's media player mode: the next TV picture category, for comparing them (below) |
| Yellow | Picture shape: full screen, or 4:3 with bars. Direct picture mode only |
| Blue | The signal in a word (Good, Interference detected or Bad), with what is on now and next. Pressed again while that shows: the details, for testing (the video as the stream describes it, the picture mode, the TV picture category chosen and why, reception, and in the direct mode what the graphics helper is doing) |
| Red | Help: this list, on the TV |
| Back | Leave Live TV HDHR |

Volume and mute are the TV's own. Live TV HDHR starts on the channel last watched. Channels are in the
HDHomeRun's own order; to hide or reorder channels, do it on the HDHomeRun's web page.

In the channel list a green dot marks the channel being watched, and each row shows the programme on
now. The Animation effect is meant for cartoons and computer animation: it takes each frame whole, so
ordinary interlaced video is better left on Standard.

**Two picture modes**, chosen in the settings panel:

| | Direct, decoded in hardware (the default) | TV's own player and picture processing |
|---|---|---|
| Who shows the picture | Live TV HDHR itself: the TV's hardware decoder decodes it, the graphics chip deinterlaces and scales it, and it goes straight onto the video plane; Live TV HDHR plays the sound and keeps the two in step | The TV's own media player, which decodes, deinterlaces, scales, reduces noise and sharpens as it does for its own tuner's channels |
| Picture | The best of the two; the one this page describes | The TV's own processing. Live TV HDHR has the TV treat an interlaced channel as a broadcast, not as a video file: as a file it would look for film and comb ordinary video |
| SD picture effect and picture shape | Yes | No: the settings panel shows them greyed, and Green and Yellow say so |
| Choice of sound track | Yes | No: the channel's main sound track |
| What it needs of the TV | Everything in "What it needs" below | The TV's media player, and the maker's picture-processing control for the broadcast treatment |

The second is the one to try on a TV where the first does not work: it uses much less of what is
particular to this TV.

A third mode, **TV's media player**, also lets the TV do the picture processing, but sets the picture
up as the TV's own media app does rather than as it does for a web page. On this TV that gives a clearly
better picture than the second mode, SD especially: the TV prepares a full-HD picture box for it (not a
4K one) and uses the media app's processing. A web page cannot ask for that set-up, so the relay does: a
small script, `media-helper.js`, run with the TV's own Node.js program, drives the TV's media player
through the same model calls the media app uses, while Live TV HDHR's page stays on top with the banner,
list, guide and settings. That player is made for files, so the relay holds the first 2.5 seconds of
each channel back and hands them over at once (without that, HD stuttered for about ten seconds after a
change); a channel change therefore takes a moment longer. By default the TV chooses its picture
category; Green steps through the other broadcast categories that fit the channel, for comparing them,
and the choice is remembered for each channel (the TV reads the category only when a channel starts, so
each press restarts the channel). Blue pressed twice shows the player's state and the category in use.
It is newer and less tried than the other two, and needs the TV's Node.js program and model add-on (the
installer checks for them).

**The settings panel** (Right; Left or Back closes it) has these rows:

| Row | What it sets |
|---|---|
| Picture mode | Direct, decoded in hardware; the TV's own player and picture processing; or the TV's media player (above) |
| SD picture effect | Off, Standard or Animation (the Green button). Direct picture mode only |
| TV picture category, this channel | In the TV's media player mode, in place of the row above: the TV's own choice, or a category chosen by hand (the Green button) |
| Picture shape, this channel | Full screen or 4:3 with bars (the Yellow button); remembered for each channel. Direct picture mode only |
| Channel up / down goes through | All channels, or favourites only |
| Subtitles | On or off (entering 460 on the number buttons does the same) |
| Sound track, this channel | Which of the channel's sound tracks is played, where it has more than one (audio description, for example); remembered for each channel. Direct picture mode only |
| Programme guide from | Silicondust's service and then the broadcast, or the broadcast only ("What it asks of the internet" below) |
| HDHomeRun | Which HDHomeRun to use, where there is more than one |
| Help | The button list |

Radio channels are in the list too. They have no picture: the page shows the station's name, and the
sound is played through the TV's own media player.

## The native version, for alvidaa's Lane 4

[alvidaa](https://github.com/carteakey/alvidaa)'s Lane 4 is a launcher of its own that starts programs, not only web
pages. For it there is a package, `livetv-hdhr-<version>.tar.gz` on the Releases page: the same relay, converter and
graphics helper, with the page replaced by a program that draws the banner, lists, guide and settings itself.
It needs neither the web version nor the vidaa-retro launcher service, and can be on the TV beside the web version.

Use alvidaa v4.1 or later. In a copy of it, with its Lane 4 launcher already on the TV:

```sh
python backends/directfb-launcher/tv-runner/install-standalone.py install-app livetv-hdhr-0.2.0.tar.gz --host <tv> --port <port> --key <key> --execute
```

Without `--execute` it changes nothing on the TV. `remove-app livetv-hdhr` in place of `install-app <file>` takes it off again.

It is also in alvidaa's Homebrew catalog, as `vidaa-livetv-hdhr`. That way needs no download first: alvidaa fetches the
package from our Releases page and checks it.

```sh
python tools/homebrew/homebrew.py install vidaa-livetv-hdhr --host <tv> --port <port> --key <key> --execute
```

To remove it, use the tool you installed it with (`uninstall vidaa-livetv-hdhr` for this one).

**What it does not have yet**, next to the web version: the "TV's own player" picture mode, and choosing the TV's
picture preset by the kind of programme. Favourites and settings are its own, not shared with the web version.

**Tested** on the one TV above, on 2026-12-22, in two trials of alvidaa's launcher (v4.0 with its HDMI4 fix):
playing in both picture modes, the menus over the picture, the guide and logos, and leaving.
It has not been run on alvidaa v4.1 yet, and installing from the catalog has been tried only into a folder on a PC, not
on a TV. On alvidaa v4.0, leaving any app ends the launcher if the TV's current input is HDMI4; v4.1 has the fix.

What it is made of and how to build it: [native/](native/README.md).

## What it needs

**A Hisense VIDAA TV that is already rooted, with root SSH working** (see the top of this page), and
these parts of its firmware, all of which the installer's check looks for:

| | |
|---|---|
| A 64-bit ARM kernel that also runs 32-bit programs | The converter is a 64-bit static program; the relay and the graphics helper are 32-bit, because the TV's graphics library is |
| MediaTek's hardware video decoder at `/dev/video1`, with its memory pools under `/dev/dma_heap` | Decoding H.264 and MPEG-2 without the processor |
| The maker's display interface, `libmi.so` (`MI_DISP_*`) | Putting pictures on the video plane |
| A Mali graphics chip driver (`libmali.so`), DirectFB 1.4, ALSA | Deinterlacing, scaling and the picture effects; joining the TV's graphics system; sound |
| The maker's picture-processing control, `/proc/utopia_mdb/pq` | In the TV's-own-player mode, having the TV treat a channel as a broadcast. Without it that mode still plays, with the TV's handling for video files |
| The Home screen's tile list at `/APPS/websdk/Appinfo.json` | The tile |

**A way to start a program that is not a web page.** A VIDAA Home tile is only a web page; it cannot
start a program on the TV by itself, and Live TV HDHR's work is done by programs (the relay, the converter,
the graphics helper). So the TV needs something that can start one when the tile asks:

- **The launcher service from [vidaa-retro](https://github.com/rtype-cpu/vidaa-retro)**, our sister
  project, does exactly this, and is what the installer sets up: it uses the launcher already on the
  TV if there is one, or installs the copy that comes in the installer zip. If you have vidaa-retro's
  emulators and games on your TV, you already have it.
- **Any other method is fine.** All the page needs is the relay running on the TV as root and
  answering on the TV's own address, `127.0.0.1:18555`. Start `/APPS/hdhr/hdhr-relay auto 18555 <idle
  seconds>` however you like (another launcher, a start-up script, by hand over SSH) and the page
  uses it; the relay stops itself after that many seconds without a caller. The page asks the
  vidaa-retro launcher first and then simply waits for the relay to answer, so a relay started some
  other way needs no launcher at all. For this path, run the installer with `--no-launcher`: it puts
  the three programs, the page and the Home tile on the TV and touches nothing of any launcher, and
  starting the relay is then yours to arrange ([installer/](installer/README.md) has the details).

**An HDHomeRun that serves its channels over HTTP** (`/auto/v<channel>`), which all current models do.
It has only been used with a DVB-T model. Pictures and sound from North American (ATSC) broadcasts
play, at 59.94 pictures a second, from recordings; an ATSC or cable HDHomeRun itself has not been
tried, and programme names and subtitles are read the DVB way (readers for North American captions and
programme information are written but not yet connected: [docs/captions.md](docs/captions.md)).

## What it asks of the internet

Only Silicondust's own service for HDHomeRun owners, and only for two things; everything else stays on
the home network.

- **The programme guide and what is on now.** By default the page first asks Silicondust's guide
  service (`api.hdhomerun.com`), and to do so sends it the access code your HDHomeRun reports for
  itself (its "DeviceAuth", which changes daily).
- **Channel logos.** The guide's answer names a small logo for most channels; the page loads those it
  shows from Silicondust's picture server (`img.hdhomerun.com`).

To keep Live TV HDHR entirely on the home network, open settings (Right) and set **Programme guide from** to
"The broadcast only": the guide and what is on then come from the broadcast itself, no logos are
shown, and nothing is asked of the internet. If the service is unreachable or ever goes away, the same
thing happens by itself: nothing breaks, the list is only plainer.

The logos are the broadcasters' own marks, served by Silicondust. None is included in this repository
or in an installer zip.

## How it works

    HDHomeRun --(home network)--> converter --> hardware decoder --> graphics helper --> video plane
                                  (takes the     (/dev/video1)        (deinterlaces,
                                   stream apart;                       scales, shows,
                                   decodes sound)                      plays the sound)

- **The page** (`tile/tvplayer.template.html`) is the tile. It is see-through: the pictures are on the
  video plane behind it, and it draws the channel banner, list, guide and menus on top. It asks the
  launcher to start the relay, and then talks only to the relay.
- **The relay** (`relay/hdhr-relay.c`) runs on the TV for as long as the page is open. It finds the
  HDHomeRun, serves its channel list to the page, and for each channel starts the converter and the
  helper and stops them again. It ends by itself ten seconds after the page goes away.
- **The converter** is FFmpeg 7.1.1, cut down to what is needed, with three additions from this
  project (`src/`). It reads the HDHomeRun's stream, passes the compressed pictures on untouched, and
  decodes the sound.
- **The graphics helper** (`src/tvgpu_helper.c`) feeds the compressed pictures to the hardware decoder,
  has the graphics chip turn each decoded frame into full 1920x1080 pictures drawn straight into
  display memory, hands them to the video plane, plays the sound through the TV's shared output, and
  times the pictures against the sound.

A small client for the HDHomeRun's control port (`relay/hdhrctl.c`) asks the tuner that is playing a
channel to pass on the broadcaster's programme information as well, so that no second tuner is needed
for it: [docs/hdhomerun-control.md](docs/hdhomerun-control.md).

Three small readers in `relay/` take what they need out of the transport stream, each with a test
program that runs on a recording: [now and next and the schedule](docs/now-and-next.md) from the
broadcast's own programme information, [subtitles](docs/subtitles.md) from teletext, and the
[picture's shape](docs/shape.md) (4:3 or wide), which is what a standard-definition channel is shown in
unless the viewer chooses otherwise with Yellow.

## Finding your way around

**To use it:**

| | |
|---|---|
| `install.bat`, `uninstall.bat`, [installer/](installer/README.md) | The installer, and what it does to the TV |
| [SECURITY.md](SECURITY.md) | What installing means for your TV, in plain terms |
| `prebuilt/` | The ready-built programs the installer copies (in the installer zip; not kept in the repository) |

**To understand or build it:**

| | |
|---|---|
| [docs/building.md](docs/building.md) | Building everything from source |
| [docs/performance.md](docs/performance.md) | Processor use, drawing times and channel-change time |
| [docs/sixty.md](docs/sixty.md) | Picture rates and sizes: 50 and 59.94, and broadcasts in other sizes |
| [docs/now-and-next.md](docs/now-and-next.md), [docs/subtitles.md](docs/subtitles.md), [docs/shape.md](docs/shape.md) | The three readers, what they give, and how to try them on a recording |
| [docs/hdhomerun-control.md](docs/hdhomerun-control.md) | The HDHomeRun's control port, and the tuner lock the relay takes and releases |
| `relay/`, `src/`, `tile/` | The relay, the helper and FFmpeg additions, the page |
| [native/](native/README.md) | The native version for alvidaa's Lane 4: the program, its tests and its package |
| `tv/`, `tools/` | Scripts that run on the TV for measuring; build wrappers and PC-side test programs |
| [THIRD-PARTY.md](THIRD-PARTY.md), `licenses/` | What the ready-built programs are made from, and under which licences |

## Reports and fixes

Both are welcome. If you have worked out a fix, send it as a pull request. If you have found a problem
and have no code for it, open a bug report: say which TV and firmware, which HDHomeRun, and what you
saw. Reports from other TVs with a similar processor are especially useful, whether it worked or not.

## How this was made: AI use

In the interest of transparency: **most of this project was written by an AI assistant.** The relay,
the graphics helper, the FFmpeg additions, the page, the installer and these pages were written by
Anthropic's Claude (through Claude Code), working with the TV's owner. The owner set the goals, made
the decisions, and did the testing that needs a person: watching the screen and saying what was wrong.
The assistant wrote and ran the code, and worked out how the TV's decoder and video plane can be
reached.

What that means for you:

- The code has been tested by use on one TV. It has **not** had an independent review by an
  experienced developer. Read it with that in mind before running anything as root on your own TV.
- Statements in these pages about what was tested and what was not are meant literally.
- FFmpeg and Anime4K are not AI work: each is its authors' own, used under its licence and credited
  below.

## Credits and thanks

- **[alvidaa](https://github.com/carteakey/alvidaa)** by carteakey and its contributors: the root path
  for VIDAA TVs. Root access to the test TV, and the knowledge of its services and Home tiles, come
  from that project.
- **[FFmpeg](https://ffmpeg.org/)** and its contributors: the converter is FFmpeg.
- **[Anime4K](https://github.com/bloc97/Anime4K)** by bloc97 and its contributors: the Animation
  picture effect is its "Restore" and "Upscale" networks, small size, run as shaders on the TV's
  graphics chip with the weights unchanged.
- **[Silicondust](https://www.silicondust.com/)**, for a tuner that serves plain transport streams over
  HTTP, for publishing how to find and control it (the relay speaks to it in its own code, written
  from the packet format described in their published
  [libhdhomerun](https://github.com/Silicondust/libhdhomerun) headers; none of their code is used),
  and for the guide service and channel logos they provide to HDHomeRun owners.
- **[Zig](https://ziglang.org/)**, used as the cross compiler, and the **musl** C library it carries.
- Sister projects for the same TV: [vidaa-retro](https://github.com/rtype-cpu/vidaa-retro) (emulators
  and games; its launcher service starts this project's relay) and
  [sdl2-vidaa](https://github.com/rtype-cpu/sdl2-vidaa) (SDL2 for the TV).

## Licence

The code written for this project is under the MIT licence, see [LICENSE](LICENSE). The ready-built
converter is FFmpeg under the LGPL, version 2.1 or later, and the graphics helper carries Anime4K's
shader programs under their own MIT licence; [THIRD-PARTY.md](THIRD-PARTY.md) has the details and the
notices, and [NOTICE](NOTICE) says which files this project's licence covers.

Hisense, VIDAA, MediaTek, Mali, HDHomeRun and Silicondust are their owners' names and product names,
used here only to say what the software runs on and talks to.
