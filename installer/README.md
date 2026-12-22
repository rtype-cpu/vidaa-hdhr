# Installing from a PC

`install.py` puts the ready-built programs on the TV for you and sets up the Home-screen tile. It runs
on the PC, talks to the TV over SSH, and needs only Python 3 and the SSH tool that goes with your key.

```sh
python installer/install.py
```

It asks for the TV's address and for your key file. On Windows you can double-click `install.bat` in
the top folder instead. To give them on the command line:

```sh
python installer/install.py --tv TV_IP --key path/to/your/private/key
```

The address, the port and the path of your key (not the key) are remembered in
`.vidaa-hdhr-installer.json` in your home folder, so a later `--uninstall` needs no options.

Run it from the unpacked installer zip (it takes the programs from `prebuilt/`), or from a copy of the
repository after building them ([docs/building.md](../docs/building.md)). On Linux and macOS the command
is `python3`.

## What you need first

- **A rooted TV you can already reach over SSH as root.** This project does not root the TV. On the
  test TV that was done with [alvidaa](https://github.com/carteakey/alvidaa).
- **An HDHomeRun on the same home network**, with a channel scan done from its own web page.
- **The TV's address** on your network. **The SSH port** is found for you if it is one of the two
  known ones (2222 in alvidaa's notes, 8009 on the test TV); otherwise the script asks, or give `--port`.
- **Your private key** for the TV's root user, in either form:

| Your key | What the script uses | Comes with |
|---|---|---|
| OpenSSH private key (the usual kind, as made by `ssh-keygen`; a text file) | the `ssh` command | Windows 10 and 11, macOS, Linux |
| PuTTY key (`.ppk`, made by PuTTYgen) | PuTTY's `plink` command | PuTTY |

The script tells the two apart by the first line of the file. It hands the file to `ssh` or `plink` and
does nothing else with it: it does not read the rest, copy it or change it.

With a PuTTY key, `plink` must already know the TV: connect to it once with PuTTY and accept its key,
or give the TV's fingerprint with `--hostkey`. With an OpenSSH key, the TV's identity is remembered on
the first connection and checked from then on, the same as answering "yes" to `ssh`'s own question.
On Linux and macOS `ssh` refuses a key file that other users can read: `chmod 600` it.

## What it does

It asks before every step that changes anything on the TV.

1. **Checks the TV** (reads only). `tvcheck.sh` is sent down the SSH connection and run from there, so
   not even the check is copied to the TV. Each line it prints starts with `ok`, `DIFF` (different from
   the test TV; it may still work) or `STOP` (the ready-built programs cannot work here). With any
   `STOP` line the script ends and nothing is installed. If Live TV HDHR is running on the TV it also ends,
   and asks you to close it first.
2. **Looks for an HDHomeRun** from the PC, and says what it found: model, tuners, how many channels.
   This is information only. The installer stores nothing about the HDHomeRun: the TV finds it by
   itself when Live TV HDHR starts, and remembers the address it found.
3. **Copies the three programs** to `/APPS/hdhr`: the relay, the graphics helper and the converter,
   about 5 MB. Each file is checked after copying and only then takes its place. A file that was
   already there is kept beside it as `<name>.before-install-<date>`. Files that are already identical
   are left alone, so running it again is harmless.
4. **Checks that each program starts**, without showing anything on the TV: the converter is asked for
   its version, and the system's loader is asked whether the other two have every library they need.
5. **Sets up the Home-screen tile** (below).

## The Home-screen tile

A tile is only a web page; it cannot start a program itself. It asks a small launcher service on the
TV to do so. That service, `vidaa-app-launcher`, belongs to the
[vidaa-retro](https://github.com/rtype-cpu/vidaa-retro) project. Step 5:

- uses the launcher already on the TV if there is one. If there is none, it installs the copy that
  comes in the installer zip, makes a token for this TV (a shared secret between the launcher and the
  tile's page, made on your PC, sent straight to the TV and never shown), and adds the launcher to the
  TV's start-up services;
- adds one line for Live TV HDHR to the launcher's list of programs (`/APPS/launcher/allowlist`), and gives
  the launcher its own name for the relay (a hard link, so nothing is stored twice);
- writes the tile's page to `/var/local/hdhr/index.html`, with the TV's token put in on the way;
- adds the tile "Live TV HDHR", with its icon, to the Home screen's tile list `/APPS/websdk/Appinfo.json`.

Every file it changes is kept beside the new one. **A new tile appears after the TV is restarted**;
the script asks whether to restart it and does not do so otherwise. Updating a tile that is already
there needs no restart.

[SECURITY.md](../SECURITY.md) says what the launcher and the relay can and cannot do.

Installing the launcher is only offered where the TV has what it depends on: JavaScript start-up
services with a `re_sshd` service among them, and the package installer's socket. That is the root
set-up the test TV has. Without the launcher the programs are still installed, but there is no tile.

### Without a launcher: `--no-launcher`

If you start programs on your TV some other way, the tile needs no launcher at all: the page asks the
launcher first, and then simply waits for the relay to answer on the TV's own address,
`127.0.0.1:18555`. With `--no-launcher`, step 5:

- writes the tile's page to `/var/local/hdhr/index.html` with no launcher token in it;
- adds the tile to the Home screen's tile list;
- reads, installs and changes nothing of any launcher: no line in a launcher's list, no second name
  for the relay, no token, no start-up service. A launcher already on the TV is left exactly as it is.

Starting the relay is then yours to arrange. Have this started as root each time the tile is opened, or
keep it running:

```sh
/APPS/hdhr/hdhr-relay auto 18555 <idle seconds>
```

`<idle seconds>` is how long the relay waits with no page calling it before it stops by itself (the
launcher uses 10). The page waits several seconds for the relay after it opens; if none answers it says
that Live TV HDHR could not start because its relay is not running, and the tile has to be opened again
once the relay is running. `--uninstall` takes off exactly what was installed and leaves any launcher
alone.

## Options

| | |
|---|---|
| `--check-only` | Steps 1 and 2 only. Nothing is copied to the TV or started on it |
| `--yes` | Do not ask; take the default answer everywhere. It never restarts the TV in this mode |
| `--tile`, `--no-tile` | Set up the tile, or leave it out, without asking |
| `--no-launcher` | Set up the page and the tile with no launcher service, for a TV where you start the relay another way (above) |
| `--port`, `--user` | The TV's SSH port and user (`root`) |
| `--hostkey` | PuTTY keys only: the TV's host key fingerprint |
| `--from FOLDER` | Take the built files from another folder than `prebuilt/` |
| `--launcher-from FOLDER` | A copy of the vidaa-retro project, to take the launcher from on a TV that has none (when the built files do not carry it) |
| `--uninstall` | Take off what this script installed |
| `--trial` | For testing the installer itself: install under other names (`/APPS/hdhr-trial`, its own tile and launcher line) beside an existing Live TV HDHR, which is left alone. The trial copy is not for watching. `--trial --uninstall` takes it off |

## Taking it off again

```sh
python installer/install.py --uninstall
```

or double-click `uninstall.bat`. Close Live TV HDHR on the TV first.

The script keeps a list on the TV, `/APPS/hdhr/installed.txt`, of every file it copied, every folder it
made, and the tile and launcher line it added. Uninstalling:

- takes the tile out of the Home screen's list (it goes from the screen at the next restart) and Live
  TV's line out of the launcher's list;
- removes each file only if it is still exactly the file that was installed, and puts back the older
  file where one was kept;
- removes the small files the programs write as they run (the remembered HDHomeRun address and two
  logs under `/tmp`);
- removes folders only if they are then empty.

The launcher service is removed only if this script installed it and nothing else is on its list. Its
token and log are left.

## Installing with an AI assistant

If you use an AI coding assistant that can run commands on your PC (Claude Code and the like), it can
do the install with you. [AI-INSTALL.md](AI-INSTALL.md) is written for the assistant to read. Open your
assistant in the folder where you unpacked this project and tell it:

```text
Read installer/AI-INSTALL.md and follow it to install Live TV HDHR on my TV.
```

**You stay in charge of the TV.** The instructions tell the assistant to ask before anything that
changes a file on the TV or restarts it, never to open your key, and to stop and report when something
does not match. If it wants to break one of those rules "just to test", say no.

## Tested, and not

All on the one test TV, from a Windows PC with an OpenSSH key.

**Tested:**

- The check, and the search for the HDHomeRun.
- An install over an existing Live TV HDHR: the three programs are replaced and the older ones kept; a page,
  tile and launcher line that are already right are left alone.
- The check that each installed program starts, and a recorded clip and a live channel played by the
  newly installed programs.
- `--uninstall`: afterwards every file on the TV has the checksum it had before the install.
- The first-time path, by `--trial` (an install beside the existing one under other names): a new
  folder, the three release-build programs, a new launcher line, a new page and a new tile; and
  `--trial --uninstall`, which removes all of it and leaves the Home screen's tile list and the
  launcher's list byte for byte as they were.
- The release build of the helper, installed that way, playing standard-definition, high-definition and
  59.94-a-second clips with no frames skipped.
- `--no-launcher`, by `--trial`: the three programs, a page with no token and a new tile were installed,
  and the launcher's list, token and name for the relay kept their checksums. With the trial relay
  started by hand over SSH, the page played a live channel. `--trial --uninstall` then removed all of it
  and left the tile list, the launcher's files and the existing Live TV HDHR byte for byte as they were.

**Not yet tested:**

- A first install on a TV that has never had Live TV HDHR: the restart a new tile needs, and the new tile
  appearing on the Home screen.
- Installing the launcher service itself (the test TV already has it).
- `--no-launcher` on a TV that really has no launcher, and its tile opened from the Home screen with a
  relay started by another launcher or a start-up script (the trial's page was opened in a PC browser).
- PuTTY keys through `plink`; running the installer on macOS or Linux.
- A TV on the stock Home screen; any other TV; any HDHomeRun but a DVB-T CONNECT QUATRO.
