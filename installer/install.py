#!/usr/bin/env python3
"""vidaa-hdhr installer: puts Live TV HDHR (for an HDHomeRun) on a rooted Hisense VIDAA TV, from a PC.

    python install.py                                   (it asks for the TV's address and your key)
    python install.py --tv TV_IP --key path/to/your/private/key        (python3 on Linux and macOS)

It talks to the TV over SSH with the tools already on the PC and needs nothing but Python 3:
  - an OpenSSH private key  -> the `ssh` command (part of Windows 10/11, macOS and Linux)
  - a PuTTY key (.ppk)       -> PuTTY's `plink` command
The key file is only handed to that command. This script never opens it beyond its first line (to see
which kind it is), never copies it and never changes it.

What it does, asking before each step that changes anything:
  1. connects, and runs the read-only compatibility check (tvcheck.sh, piped in; nothing is copied for it)
  2. looks for an HDHomeRun from this PC (information only: the TV finds it by itself)
  3. copies the three programs, keeping a dated copy of anything it replaces, and checks each copy
  4. checks that each program starts (nothing is shown on the TV)
  5. sets up the Home-screen tile: the launcher service's entry, the tile's page and the tile itself
It writes a list of what it installed to /APPS/hdhr/installed.txt on the TV; `--uninstall` uses that list
to take everything off again and put back what was there before.

It does not restart the TV unless you say so. Other options: --check-only, --yes, --no-tile, --no-launcher,
--from, --launcher-from, --port, --user, --hostkey, --uninstall. Running it again is harmless: what is already
there is left alone.
"""
import argparse
import datetime
import hashlib
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
HOME = "/APPS/hdhr"                             # the programs' folder on the TV
LIST = HOME + "/installed.txt"
PAGES = "/var/local/hdhr"                       # the tile's page
TODAY = datetime.date.today().strftime("%Y-%m-%d")
PY = "python" if os.name == "nt" else "python3"
LIBPATH = ("pid=$(grep -l '^SystemUI' /proc/[0-9]*/comm 2>/dev/null | awk 'NR==1' | sed 's#/proc/##; s#/comm##'); "
           "export LD_LIBRARY_PATH=$(sed 's/\\x00/\\n/g' /proc/$pid/environ | grep '^LD_LIBRARY_PATH=' | sed 's/^[^=]*=//'); ")

# (file in the folder of built files, place on the TV, how to check it starts)
PROGRAMS = [
    ("hdhr-relay", HOME + "/hdhr-relay", "loads"),          # 32-bit: finds the HDHomeRun, serves the page, starts the other two
    ("tvgpu-helper", HOME + "/tvgpu-helper", "loads"),      # 32-bit: hardware decoding, graphics chip, display, sound
    ("ffmpeg", HOME + "/ffmpeg", "version"),                # 64-bit, static: takes the HDHomeRun's stream apart
    ("media-helper.js", HOME + "/media-helper.js", "script"),  # run with the TV's own Node.js: the "TV's media player" picture mode
]
PHOENIX = "/APPS/pkgs/tv.vidaa.app.phoenix/current/bin/phoenix"   # the TV's own Node.js program, which runs media-helper.js
PAGE = "tvplayer.html"                          # the tile's page, with @TOKEN@ where the launcher's token goes
ICON = "hdhr.png"
TILE_ID, TILE_TITLE = "hdhr", "Live TV HDHR"
LAUNCH_KEY = "hdhrtv"
LAUNCH_LINE = "hdhrtv=Launcher-hdhrtv auto 18555 10"   # find the HDHomeRun itself; port; seconds without a caller before it exits
LAUNCHER = "/APPS/launcher"
APPINFO = "/APPS/websdk/Appinfo.json"           # the Home screen's list of tiles
PACKAGE = "/APPS/re.vidaa-app-launcher.ipk"     # the launcher's package, which the TV reinstalls at every start
LEFTOVERS = [HOME + "/hdhomerun.addr", "/tmp/hdhr-direct.log", "/tmp/tvgpu-notes.log", "/tmp/hdhr-nownext", "/tmp/hdhr-schedule", "/dev/shm/hdhr-subs.json", "/dev/shm/hdhr-tracks.json", "/dev/shm/hdhr-shape.json", "/dev/shm/hdhr-page.json", "/dev/shm/tvgpu-clock"]   # written by the programs as they run


def stop(msg):
    print("\n" + msg)
    sys.exit(1)


def ask(question, default=True, yes=False):
    if yes:
        return default
    while True:
        try:
            a = input("%s [%s] " % (question, "Y/n" if default else "y/N")).strip().lower()
        except EOFError:                    # nobody there to answer: take the default
            print()
            return default
        if not a:
            return default
        if a in ("y", "yes"):
            return True
        if a in ("n", "no"):
            return False


def md5_of(path):
    h = hashlib.md5()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def typed_path(text):
    """A path as people give it: perhaps in quotes, and from a Linux or macOS terminal perhaps with spaces escaped."""
    text = text.strip()
    if len(text) >= 2 and text[0] == text[-1] and text[0] in "'\"":
        text = text[1:-1]
    elif os.name != "nt":
        text = text.replace("\\ ", " ")
    return os.path.expanduser(text)


class TV:
    """Runs commands on the TV and copies files to it, through ssh or plink."""

    def __init__(self, a):
        try:
            with open(a.key, "rb") as f:
                first = f.readline(64)
        except OSError as e:
            stop("The key file cannot be read: %s" % e)
        self.putty = first.startswith(b"PuTTY-User-Key-File")
        target = "%s@%s" % (a.user, a.tv)
        if self.putty:
            tool = shutil.which("plink")
            if not tool:
                stop("This is a PuTTY key (.ppk), which needs PuTTY's `plink` command, and plink was not found.\n"
                     "Install PuTTY (it includes plink), or export the key from PuTTYgen with\n"
                     "Conversions > Export OpenSSH key and give that file to --key instead.")
            self.base = [tool, "-batch", "-ssh", "-i", a.key, "-P", str(a.port)]
            if a.hostkey:
                self.base += ["-hostkey", a.hostkey]
            self.base.append(target)
        else:
            tool = shutil.which("ssh")
            if not tool:
                stop("The `ssh` command was not found. On Windows 10/11 add it in Settings > System >\n"
                     "Optional features > OpenSSH Client.")
            # accept-new: the TV's identity is remembered the first time and checked ever after,
            # the same as answering "yes" to ssh's own first-connection question.
            self.base = [tool, "-i", a.key, "-p", str(a.port), "-o", "BatchMode=yes", "-o", "ConnectTimeout=15",
                         "-o", "StrictHostKeyChecking=accept-new", target]
        self.kind = "plink (PuTTY key)" if self.putty else "ssh (OpenSSH key)"

    def run(self, command, data=None, timeout=300):
        try:
            if data is None:
                r = subprocess.run(self.base + [command], stdin=subprocess.DEVNULL, capture_output=True, timeout=timeout)
            else:
                r = subprocess.run(self.base + [command], input=data, capture_output=True, timeout=timeout)
        except subprocess.TimeoutExpired:
            return 124, "", "no answer within %d seconds" % timeout
        out = r.stdout.decode("utf-8", "replace")
        err = "\n".join(l for l in r.stderr.decode("utf-8", "replace").splitlines()
                        if "post-quantum" not in l and "store now, decrypt later" not in l and "may need to be upgraded" not in l)
        return r.returncode, out, err

    def put(self, local, remote, program):
        """Copies one file. Returns ('same' | 'new' | 'replaced:<backup>', md5). The copy is checked before it takes the old file's place."""
        want = md5_of(local)
        rc, out, _ = self.run("md5sum '%s' 2>/dev/null" % remote)
        have = out.split()[0] if rc == 0 and out.split() else ""
        if have == want:
            return "same", want
        folder = remote.rsplit("/", 1)[0]
        with open(local, "rb") as f:
            data = f.read()
        rc, out, err = self.run("mkdir -p '%s' && cat > '%s.new' && md5sum '%s.new'" % (folder, remote, remote), data=data, timeout=1800)
        got = out.split()[0] if out.split() else ""
        if rc != 0 or got != want:
            self.run("rm -f '%s.new'" % remote)
            stop("Copying %s failed (%s). Nothing was replaced." % (remote, err.strip() or "the copy on the TV does not match"))
        backup = ""
        if have:
            backup = "%s.before-install-%s" % (remote, TODAY)
            self.run("[ -e '%s' ] || cp -p '%s' '%s'" % (backup, remote, backup))
        rc, _, err = self.run("%s mv '%s.new' '%s'" % ("chmod 755 '%s.new' &&" % remote if program else "", remote, remote))
        if rc != 0:
            stop("Could not put %s in place: %s" % (remote, err.strip()))
        return ("replaced:" + backup) if have else "new", want


def edit_in_place(tv, path, new_bytes, label):
    """Replaces a file's contents without changing who owns it. Keeps one dated copy of the old contents."""
    backup = "%s.before-install-%s" % (path, TODAY)
    rc, out, err = tv.run("[ -e '%s' ] || cp -p '%s' '%s'; cat > '%s.tmp-install' && md5sum '%s.tmp-install'" % (backup, path, backup, path, path), data=new_bytes)
    got = out.split()[0] if out.split() else ""
    if rc != 0 or got != hashlib.md5(new_bytes).hexdigest():
        tv.run("rm -f '%s.tmp-install'" % path)
        stop("Could not prepare the new %s (%s). Nothing was changed." % (label, err.strip() or "the copy does not match"))
    rc, out, err = tv.run("cat '%s.tmp-install' > '%s' && rm -f '%s.tmp-install' && md5sum '%s'" % (path, path, path, path))
    if rc != 0 or not out.split() or out.split()[0] != got:
        stop("Writing %s failed: %s\nThe old one is kept as %s." % (path, err.strip(), backup))
    return backup


def check(tv):
    print("\n== 1. Is this TV the right kind? (reads only; nothing is copied or started) ==")
    script = open(os.path.join(HERE, "tvcheck.sh"), "rb").read().replace(b"\r\n", b"\n")
    rc, out, err = tv.run("sh -s", data=script, timeout=120)
    print(out.rstrip())
    lines = out.splitlines()
    if not any(l.startswith("VERDICT") for l in lines):
        stop("The check did not finish (%s). Nothing was installed." % (err.strip() or "no verdict"))
    stops = sum(1 for l in lines if l.startswith("STOP"))
    if stops:
        stop("The check found %d thing(s) that stop Live TV HDHR from working here (the STOP lines).\n"
             "Nothing was installed. installer/README.md says what each line means." % stops)
    return any(l.startswith("BUSY") for l in lines), sum(1 for l in lines if l.startswith("DIFF"))


def find_hdhomerun():
    """Asks the home network, from this PC, whether an HDHomeRun is there. Information only."""
    import json
    import socket
    import urllib.request
    import zlib
    print("\n== 2. Is there an HDHomeRun on the network? (asked from this PC; information only) ==")
    body = bytes([0x00, 0x02, 0x00, 0x0c, 0x01, 0x04, 0x00, 0x00, 0x00, 0x01, 0x02, 0x04, 0xff, 0xff, 0xff, 0xff])
    packet = body + (zlib.crc32(body) & 0xFFFFFFFF).to_bytes(4, "little")
    found = []
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        s.settimeout(0.4)
        for _ in range(4):                      # asked a few times: the first answer is often lost
            try:
                s.sendto(packet, ("255.255.255.255", 65001))
            except OSError:
                break
            try:
                while True:
                    data, sender = s.recvfrom(1500)
                    if len(data) >= 8 and data[1] == 0x03 and sender[0] not in found:
                        found.append(sender[0])
            except OSError:
                pass
            if found:
                break
        s.close()
    except OSError:
        pass
    if not found:
        print("None answered from this PC. That may only mean this PC is on a different part of the network.")
        print("The TV looks for the HDHomeRun itself each time Live TV HDHR starts, so nothing needs setting.")
        return
    for address in found:
        try:
            about = json.loads(urllib.request.urlopen("http://%s/discover.json" % address, timeout=4).read().decode("utf-8", "replace"))
            lineup = json.loads(urllib.request.urlopen("http://%s/lineup.json" % address, timeout=8).read().decode("utf-8", "replace"))
        except (OSError, ValueError):
            print("An HDHomeRun answered, but its details could not be read.")
            continue
        firmware = str(about.get("FirmwareName", ""))
        print("Found: %s (%s), %s tuners, %d channels in its list." % (about.get("FriendlyName", "HDHomeRun"), about.get("ModelNumber", "?"),
                                                                         about.get("TunerCount", "?"), len(lineup)))
        if not lineup:
            print("  Its channel list is empty: run a channel scan from the HDHomeRun's own web page first.")
        if "dvbt" not in firmware.lower():
            print("  NOT TESTED: Live TV HDHR was made with a DVB-T model (aerial TV as used in Australia and Europe).")
            print("  This one reports \"%s\". Pictures may still work; subtitles and programme names are DVB only." % firmware)
    if len(found) > 1:
        print("More than one answered. The TV uses the first one it finds and then remembers it.")


def install(tv, a, source):
    print("\n== 3. Copying ==")
    sizes = sum(os.path.getsize(os.path.join(source, f[0])) for f in PROGRAMS) / 1048576.0
    print("Three programs, %.0f MB, to %s on the TV." % (sizes, HOME))
    print("Anything already there is kept beside the new file as <name>.before-install-%s." % TODAY)
    if not ask("Copy them now?", True, a.yes):
        stop("Stopped at your request. Nothing was installed.")
    records = []
    rc, out, _ = tv.run("[ -d '%s' ] && echo there || { mkdir -p '%s' && echo made; }" % (HOME, HOME))
    if "made" in out:
        records.append("dir\t%s" % HOME)
    for name, remote, _ in PROGRAMS:
        what, md5 = tv.put(os.path.join(source, name), remote, 1)
        backup = what[9:] if what.startswith("replaced:") else ""
        print("  %-9s %s%s" % ("same" if what == "same" else "copied", remote, "   (old one kept as %s)" % backup.rsplit("/", 1)[1] if backup else ""))
        if what != "same":
            records.append("file\t%s\t%s\t%s" % (remote, md5, backup or "-"))
    if records:
        tv.run("cat >> %s" % LIST, data=("# %s\n" % TODAY + "".join(r + "\n" for r in records)).encode("utf-8"))


def starts(tv):
    print("\n== 4. Does each program start? (nothing is shown on the TV) ==")
    bad = 0
    for name, remote, test in PROGRAMS:
        folder, base = remote.rsplit("/", 1)
        if test == "script":     # not a program: what it needs is the TV's own Node.js program and its model add-on
            rc, out, err = tv.run("[ -x '%s' ] && [ -f /APPS/pkgs/tv.vidaa.jsservice.basic/current/services/tvinfo/build/Release/tvinfo.node ] && echo there" % PHOENIX)
            good = "there" in out
            if not good:         # only that one picture mode needs it: the rest of Live TV HDHR works without
                print("  --   %s (this TV lacks the Node.js program it needs: the \"TV's media player\" picture mode will not work)" % remote)
                continue
        elif test == "version":  # the converter stands alone: ask it for its version
            rc, out, err = tv.run("cd '%s' && ./%s -hide_banner -version 2>&1" % (folder, base), timeout=60)
            good = "ffmpeg version" in out
        else:                    # ask the system's loader whether every library the program needs is there
            rc, out, err = tv.run(LIBPATH + "cd '%s' && /lib/ld-linux-armhf.so.3 --list ./%s 2>&1" % (folder, base), timeout=60)
            good = rc == 0 and "not found" not in out and "libc.so" in out
        print("  %-4s %s" % ("ok" if good else "FAIL", remote))
        if not good:
            bad += 1
            print("       " + "\n       ".join((out + err).strip().splitlines()[-4:]))
    return bad


def launcher_files(a, source):
    """Where a copy of the launcher service can be taken from, if the TV has none: (program, package, boot-service folder) or None."""
    places = []
    if a.launcher_from:
        places.append((os.path.join(a.launcher_from, "prebuilt", "launcher"), os.path.join(a.launcher_from, "vidaa-app-launcher", "boot-service")))
    places.append((os.path.join(source, "launcher"), os.path.join(source, "launcher", "boot-service")))
    for folder, boot in places:
        program, package = os.path.join(folder, "vidaa-app-launcher"), os.path.join(folder, "re.vidaa-app-launcher.ipk")
        if all(os.path.isfile(p) for p in (program, package, os.path.join(boot, "index.js"), os.path.join(boot, "package.json"))):
            return program, package, boot
    return None


def tile(tv, a, source):
    """The Home-screen tile: the launcher service's entry for Live TV HDHR, the tile's page, and the tile."""
    import base64
    import json
    import secrets
    print("\n== 5. The Home-screen tile ==")
    rc, out, _ = tv.run(
        "grep -l '^vidaa-app-launc' /proc/[0-9]*/comm 2>/dev/null | awk 'NR==1 {print \"running=yes\"}'; "
        "[ -x %s/vidaa-app-launcher ] && echo installed=yes; "
        "for d in /APPS/pkgs/tv.vidaa.jsservice.basic/*/services; do [ -e \"$d/serviceList.json\" ] && echo \"services=$d\"; done; "
        "[ -e /var/run/superwatch_socket ] && echo socket=yes; [ -e '%s' ] && echo appinfo=yes; "
        "for d in /APPS/pkgs/tv.vidaa.jsservice.basic/*/services/re_sshd; do [ -d \"$d\" ] && echo resshd=yes; done"
        % (LAUNCHER, APPINFO))
    facts = dict(l.split("=", 1) for l in out.splitlines() if "=" in l)
    running = facts.get("running") == "yes"
    have_launcher = running or facts.get("installed") == "yes"
    services = facts.get("services", "")
    spare = None if have_launcher else launcher_files(a, source)
    can_add_launcher = bool(spare) and services and "socket" in facts and "resshd" in facts
    if "appinfo" not in facts:
        print("This TV has no tile list at %s, so a tile cannot be added the way this script does it." % APPINFO)
        print("The programs are installed; the page and the launcher entry are left out.")
        return False
    if not a.no_launcher and not have_launcher and not can_add_launcher:
        print("The tile is only a web page: it asks a small launcher service on the TV to start Live TV HDHR.")
        print("This TV does not have that service (vidaa-app-launcher, from the vidaa-retro project).")
        if not spare:
            print("This copy of the installer does not carry it either. Install it with vidaa-retro's installer")
            print("(its Home-screen tiles step), or give this script a copy of that project with --launcher-from,")
            print("then run this again. (If you start the relay another way, --no-launcher sets up the page and")
            print("the tile without any launcher.)")
        else:
            print("It needs the kind of root set-up the test TV has (JavaScript start-up services with a re_sshd")
            print("service among them, and the package installer's socket), which this TV does not show.")
        print("The programs are installed; the tile is left out.")
        return False
    if a.no_launcher:
        print("The tile is a small page on the TV. With --no-launcher nothing of a launcher service is read,")
        print("installed or changed, and the page is given no launcher token: starting Live TV HDHR's relay is")
        print("left to you (what that takes is said at the end). This step:")
    else:
        print("The tile is a small page on the TV. It asks a launcher service to start Live TV HDHR's relay. This step:")
    if a.no_launcher:
        pass
    elif have_launcher:
        print("  - uses the launcher service already on this TV, and adds Live TV HDHR to its list of programs")
    else:
        print("  - installs the launcher service (it listens on the TV itself only, and starts only the programs")
        print("    on its list), gives it a token for this TV, and adds it to the TV's start-up services")
    print("  - writes the tile's page to %s/index.html" % PAGES)
    print("  - adds the tile \"%s\" to the Home screen's list (%s); the old list is kept beside it" % (TILE_TITLE, APPINFO))
    want = a.tile if a.tile is not None else ask("Set up the tile?", True, a.yes)
    if not want:
        print("Tile left out.")
        return False
    records = []

    def put(local, remote, program=0):
        what, md5 = tv.put(local, remote, program)
        if what != "same":
            records.append("file\t%s\t%s\t%s" % (remote, md5, what[9:] if what.startswith("replaced:") else "-"))
        return what

    token = ""                                  # --no-launcher: the page is given no token, and nothing of a launcher is read or written
    if not a.no_launcher:
        # 1. the launcher service, only where the TV has none
        if not have_launcher:
            program, package, boot = spare
            tv.run("mkdir -p %s/bin" % LAUNCHER)
            put(program, LAUNCHER + "/vidaa-app-launcher", 1)
            put(package, PACKAGE)
        else:
            tv.run("mkdir -p %s/bin" % LAUNCHER)

        # 2. this TV's token: kept if there is a usable one, made here otherwise. It is never shown.
        rc, out, _ = tv.run("cat %s/token 2>/dev/null" % LAUNCHER)
        token = out.strip().splitlines()[0] if out.strip() else ""
        if not (16 <= len(token) <= 60 and token.isalnum()):
            if have_launcher:
                stop("The launcher on this TV has no usable token file (%s/token), so the tile's page cannot be made.\n"
                     "Nothing in the tile set-up was changed." % LAUNCHER)
            token = secrets.token_hex(16)
            rc, _, err = tv.run("cat > %s/token.new && chmod 600 %s/token.new && mv %s/token.new %s/token" % ((LAUNCHER,) * 4), data=(token + "\n").encode())
            if rc != 0:
                stop("Could not write the launcher's token: %s" % err.strip())
            records.append("file\t%s/token\t-\t-" % LAUNCHER)
            print("  a new token was made for this TV")
        else:
            print("  the TV's existing token is kept")

        # 3. the launcher's list of programs: other lines stay, ours is added or brought up to date
        rc, out, _ = tv.run("cat %s/allowlist 2>/dev/null" % LAUNCHER)
        lines = [l for l in out.splitlines() if l.split("=")[0].strip() != LAUNCH_KEY] + [LAUNCH_LINE]
        new = ("\n".join(lines) + "\n").encode()
        was = [l for l in out.splitlines() if l.split("=")[0].strip() == LAUNCH_KEY]
        if was != [LAUNCH_LINE]:                     # a line that is already ours as it stands is not recorded: it was there before
            tv.run("[ -e %s/allowlist ] && cp -p %s/allowlist %s/allowlist.before-install-%s; true" % (LAUNCHER, LAUNCHER, LAUNCHER, TODAY))
            rc, _, err = tv.run("cat > %s/allowlist.new && chmod 644 %s/allowlist.new && mv %s/allowlist.new %s/allowlist" % ((LAUNCHER,) * 4), data=new)
            if rc != 0:
                stop("Could not write the launcher's list of programs: %s" % err.strip())
            records.append("allow\t%s\t%s" % (LAUNCH_KEY, was[-1] if was else "-"))     # the line it replaced, to put back

        # 4. the launcher starts its own copy of the relay. A hard link is used where the TV allows it.
        source_file, target = HOME + "/hdhr-relay", "%s/bin/Launcher-%s" % (LAUNCHER, LAUNCH_KEY)
        rc, out, _ = tv.run("a=$(md5sum '%s' | awk '{print $1}'); b=$(md5sum '%s' 2>/dev/null | awk '{print $1}'); [ \"$a\" = \"$b\" ] && echo same || "
                            "{ [ -e '%s' ] && cp -p '%s' '%s.before-install-%s'; rm -f '%s'; ln '%s' '%s' 2>/dev/null || cp -p '%s' '%s'; echo made; }; md5sum '%s'"
                            % (source_file, target, target, target, target, TODAY, target, source_file, target, source_file, target, target))
        if "made" in out:
            rc, o2, _ = tv.run("[ -e '%s.before-install-%s' ] && echo kept" % (target, TODAY))
            records.append("file\t%s\t%s\t%s" % (target, out.split()[-2] if len(out.split()) >= 2 else "-",
                                                 ("%s.before-install-%s" % (target, TODAY)) if "kept" in o2 else "-"))

    # 5. the tile's page, with this TV's token put in
    page = open(os.path.join(source, PAGE), encoding="utf-8").read().replace("@TOKEN@", token).encode("utf-8")
    rc, out, _ = tv.run("md5sum '%s/index.html' 2>/dev/null" % PAGES)
    if not out.split() or out.split()[0] != hashlib.md5(page).hexdigest():
        had = bool(out.split())
        rc, o2, _ = tv.run("[ -d '%s' ] && echo there || { mkdir -p '%s' && echo made; }" % (PAGES, PAGES))
        if "made" in o2:
            records.append("dir\t%s" % PAGES)
        if had:
            tv.run("[ -e '%s/index.html.before-install-%s' ] || cp -p '%s/index.html' '%s/index.html.before-install-%s'" % (PAGES, TODAY, PAGES, PAGES, TODAY))
        rc, _, err = tv.run("cat > '%s/index.html.new' && chmod 644 '%s/index.html.new' && mv '%s/index.html.new' '%s/index.html'" % ((PAGES,) * 4), data=page)
        if rc != 0:
            stop("Could not write the tile's page: %s" % err.strip())
        records.append("file\t%s/index.html\t%s\t%s" % (PAGES, hashlib.md5(page).hexdigest(), ("%s/index.html.before-install-%s" % (PAGES, TODAY)) if had else "-"))
        print("  the tile's page is written")
    else:
        print("  the tile's page is already this one")

    # 6. the Home screen's list of tiles
    rc, out, err = tv.run("cat '%s'" % APPINFO)
    try:
        info = json.loads(out)
        entries = info["AppInfo"]
    except (ValueError, KeyError, TypeError):
        stop("The Home screen's tile list (%s) is not in the form expected, so it was left alone.\n"
             "The launcher entry and the page are in place; the tile itself was not added." % APPINFO)
    picture = base64.b64encode(open(os.path.join(source, ICON), "rb").read()).decode("ascii")
    entry = {"Title": TILE_TITLE, "StoreType": "hisense", "mediaId": TILE_ID, "Id": TILE_ID, "Image": "data:image/png;base64," + picture,
             "URL": "file://%s/index.html" % PAGES, "configUrlDownload": 0, "configUrl": ""}
    new_tile = True
    for i, e in enumerate(entries):
        if isinstance(e, dict) and e.get("Id") == TILE_ID:
            new_tile = False
            if e != entry:
                # the tile as it was is kept on the TV, so that uninstalling can put it back
                old = HOME + "/tile.before-install.json"
                tv.run("[ -e '%s' ] || cat > '%s'" % (old, old), data=json.dumps(e, ensure_ascii=False).encode("utf-8"))
                records.append("tile\t%s\t%s" % (TILE_ID, old))
                entries[i] = entry
                kept = edit_in_place(tv, APPINFO, json.dumps(info, ensure_ascii=False, separators=(",", ":")).encode("utf-8"), "tile list")
                print("  the tile was brought up to date (the old list is kept as %s)" % kept.rsplit("/", 1)[1])
                if e.get("Title") != TILE_TITLE:
                    print("  the Home screen shows the tile's new name, \"%s\", after the TV's next restart" % TILE_TITLE)
            else:
                print("  the tile is already on the Home screen")
            break
    else:
        entries.append(entry)
        kept = edit_in_place(tv, APPINFO, json.dumps(info, ensure_ascii=False, separators=(",", ":")).encode("utf-8"), "tile list")
        print("  tile added (the old list is kept as %s)" % kept.rsplit("/", 1)[1])
        records.append("tile\t%s\t-" % TILE_ID)

    # 7. a launcher this script installed: make the TV start it, and start it now
    if not a.no_launcher and not have_launcher:
        folder = services + "/vidaa_app_launcher"
        for name in ("index.js", "package.json"):
            data = open(os.path.join(spare[2], name), "rb").read().replace(b"\r\n", b"\n")
            rc, _, err = tv.run("mkdir -p '%s' && cat > '%s/%s' && chown 314:314 '%s' '%s/%s' && chmod 750 '%s' && chmod 640 '%s/%s'"
                                % (folder, folder, name, folder, folder, name, folder, folder, name), data=data)
            if rc != 0:
                stop("Could not install the start-up service file %s: %s" % (name, err.strip()))
            records.append("file\t%s/%s\t%s\t-" % (folder, name, hashlib.md5(data).hexdigest()))
        rc, out, _ = tv.run("cat '%s/serviceList.json'" % services)
        try:
            listed = json.loads(out)
            ids = [e.get("id") for e in listed]
        except (ValueError, AttributeError, TypeError):
            stop("The TV's list of start-up services is not in the form expected, so it was left alone.\n"
                 "The tile is added but the launcher will not start by itself after a restart.")
        if "vidaa_app_launcher" not in ids:
            # before re_sshd: on the tested firmware, services listed after it do not start
            listed.insert(ids.index("re_sshd") if "re_sshd" in ids else len(listed), {"id": "vidaa_app_launcher", "autoStart": True, "isKeepAlive": False})
            kept = edit_in_place(tv, services + "/serviceList.json", (json.dumps(listed, indent=4) + "\n").encode(), "list of start-up services")
            records.append("service\t%s/serviceList.json" % services)
            print("  launcher added to the start-up services (the old list is kept as %s)" % kept.rsplit("/", 1)[1])
        tv.run("%s/vidaa-app-launcher; sleep 1" % LAUNCHER, timeout=40)
    if not a.no_launcher:
        rc, out, _ = tv.run("grep -l '^vidaa-app-launc' /proc/[0-9]*/comm 2>/dev/null | awk 'NR==1 {print \"up\"}'; grep -i ':1F48 ' /proc/net/tcp | awk 'NR==1 {print \"listening\"}'")
        print("  launcher service: %s" % ("running and listening" if "up" in out and "listening" in out else "NOT RUNNING: see /var/local/vidaa-app-launcher.log on the TV"))
    if records:
        tv.run("cat >> %s" % LIST, data=("# %s tile\n" % TODAY + "".join(r + "\n" for r in records)).encode("utf-8"))
    if new_tile:
        print("\nThe tile shows on the Home screen after the TV has been restarted (its tile list is read at start-up).")
        if not a.yes and ask("Restart the TV now?", False):
            tv.run("reboot", timeout=20)
            print("The TV is restarting. Give it a couple of minutes.")
        else:
            print("Restart it when it suits you (switch it off at the wall for a few seconds, or `reboot` over SSH).")
    return True


def uninstall(tv, yes):
    import json
    print("\n== Taking Live TV HDHR off again ==")
    rc, out, _ = tv.run("cat %s 2>/dev/null" % LIST)
    rows = [l.split("\t") for l in out.splitlines() if l and not l.startswith("#")]
    if not rows:
        stop("There is no list of installed files on the TV (%s), so there is nothing this can safely remove." % LIST)
    rc, out, _ = tv.run("for p in /proc/[0-9]*; do c=$(cat $p/comm 2>/dev/null); case \"$c\" in hdhr-relay|Launcher-hdhrtv|tvgpu-helper) echo busy;; esac; done")
    if "busy" in out:
        stop("Live TV HDHR is running on the TV. Leave it (Back on the remote), wait ten seconds, then run this again.")
    files = [r for r in rows if r[0] == "file" and len(r) >= 4 and r[2] != "-"]
    dirs = [r[1] for r in rows if r[0] == "dir" and len(r) >= 2]
    print("%d files were installed by this script. Each is removed only if it is still the file that was installed;" % len(files))
    print("where an older file was kept, it is put back. Folders are removed only if empty.")
    if not yes and not ask("Go ahead?", False):       # --uninstall with --yes is itself the answer
        stop("Stopped at your request. Nothing was removed.")
    if any(r[0] == "tile" for r in rows):
        rc, out, _ = tv.run("cat '%s'" % APPINFO)
        try:
            info = json.loads(out)
            olds = [r[2] for r in rows if r[0] == "tile" and len(r) >= 3 and r[2] != "-"]
            added = any(r[0] == "tile" and (len(r) < 3 or r[2] == "-") for r in rows)
            before = None
            if olds and not added:               # the tile was there before this script: put it back as it was
                rc, o2, _ = tv.run("cat '%s' 2>/dev/null" % olds[0])
                try:
                    before = json.loads(o2)
                except ValueError:
                    before = None
            if before is not None:
                info["AppInfo"] = [before if (isinstance(e, dict) and e.get("Id") == TILE_ID) else e for e in info["AppInfo"]]
                edit_in_place(tv, APPINFO, json.dumps(info, ensure_ascii=False, separators=(",", ":")).encode("utf-8"), "tile list")
                tv.run("rm -f '%s'" % olds[0])
                print("  the tile that was there before is put back in the Home screen's list")
            else:
                kept = [e for e in info["AppInfo"] if not (isinstance(e, dict) and e.get("Id") == TILE_ID)]
                if len(kept) != len(info["AppInfo"]):
                    info["AppInfo"] = kept
                    edit_in_place(tv, APPINFO, json.dumps(info, ensure_ascii=False, separators=(",", ":")).encode("utf-8"), "tile list")
                    print("  tile removed from the Home screen's list (it goes from the screen at the TV's next restart)")
        except (ValueError, KeyError, TypeError):
            print("  the Home screen's tile list could not be read, so the tile was left in it")
    others = True
    if any(r[0] == "allow" for r in rows):
        rc, out, _ = tv.run("cat %s/allowlist 2>/dev/null" % LAUNCHER)
        lines = [l for l in out.splitlines() if l.split("=")[0].strip() != LAUNCH_KEY]
        others = any(l.strip() for l in lines)
        first = [r for r in rows if r[0] == "allow"][0]
        if len(first) >= 3 and first[2] != "-":   # a line that was there before this script: put it back
            lines.append(first[2])
            print("  Live TV HDHR's line in the launcher's list is put back as it was before")
        else:
            print("  Live TV HDHR's line removed from the launcher's list")
        tv.run("cat > %s/allowlist.new && chmod 644 %s/allowlist.new && mv %s/allowlist.new %s/allowlist" % ((LAUNCHER,) * 4), data=("\n".join(lines) + "\n").encode())
    launcher_ours = [r for r in files if r[1] in (LAUNCHER + "/vidaa-app-launcher", PACKAGE) or "/vidaa_app_launcher/" in r[1]]
    if launcher_ours and others:
        print("  The launcher service was installed by this script, but other programs are on its list now,")
        print("  so the launcher itself is left in place.")
        files = [r for r in files if r not in launcher_ours]
    elif launcher_ours:
        for path in sorted(set(r[1] for r in rows if r[0] == "service" and len(r) >= 2)):
            rc, out, _ = tv.run("cat '%s'" % path)
            try:
                listed = json.loads(out)
                kept_services = [e for e in listed if e.get("id") != "vidaa_app_launcher"]
                if len(kept_services) != len(listed):
                    edit_in_place(tv, path, (json.dumps(kept_services, indent=4) + chr(10)).encode(), "list of start-up services")
                    print("  launcher taken out of the TV's start-up services (one that is running keeps running until a restart)")
            except (ValueError, AttributeError, TypeError):
                print("  the list of start-up services could not be read, so the launcher's entry was left in it")
    done = set()
    for kind, path, md5, backup in reversed([r[:4] for r in files]):
        if path in done:
            continue
        done.add(path)
        rc, out, _ = tv.run("md5sum '%s' 2>/dev/null" % path)
        have = out.split()[0] if out.split() else ""
        if not have:
            print("  gone already   %s" % path)
        elif have != md5:
            print("  left alone     %s (it has changed since it was installed)" % path)
            continue
        else:
            tv.run("rm -f '%s'" % path)
            print("  removed        %s" % path)
        if backup != "-":
            rc, out, _ = tv.run("[ -e '%s' ] && mv '%s' '%s' && echo back" % (backup, backup, path))
            if "back" in out:
                print("  put back       %s" % path)
    # a relay and launcher name that were put back are two copies of one file: make them one again, as they were
    twin = "%s/bin/Launcher-%s" % (LAUNCHER, LAUNCH_KEY)
    tv.run("a=$(md5sum '%s/hdhr-relay' 2>/dev/null | awk '{print $1}'); b=$(md5sum '%s' 2>/dev/null | awk '{print $1}'); "
           "[ -n \"$a\" ] && [ \"$a\" = \"$b\" ] && ln '%s/hdhr-relay' '%s.link' 2>/dev/null && mv '%s.link' '%s'" % (HOME, twin, HOME, twin, twin, twin))
    tv.run("rm -rf " + " ".join("'%s'" % p for p in LEFTOVERS))      # two of them are folders (fixed names under /tmp)
    tv.run("mv %s %s.removed-%s" % (LIST, LIST, TODAY))
    for folder in sorted(set(dirs), key=len, reverse=True):
        rc, out, _ = tv.run("[ -d '%s' ] && [ \"$(ls -A '%s')\" = 'installed.txt.removed-%s' ] && rm -f '%s/installed.txt.removed-%s'; "
                            "[ -d '%s' ] && [ -z \"$(ls -A '%s')\" ] && rm -r '%s' && echo removed" % (folder, folder, TODAY, folder, TODAY, folder, folder, folder))
        if "removed" in out:
            print("  folder removed %s" % folder)
    print("\nDone. Left on purpose: the launcher's token and log, and anything in %s that this script did not put there." % HOME)


def main():
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(errors="replace")
        except (AttributeError, ValueError):
            pass
    p = argparse.ArgumentParser(description="Installs Live TV HDHR (for an HDHomeRun) on a rooted Hisense VIDAA TV.")
    p.add_argument("--tv", default=None, help="the TV's address on your network (asked for if left out)")
    p.add_argument("--key", default=None, help="your private key for the TV's root SSH: OpenSSH format, or a PuTTY .ppk (asked for if left out)")
    p.add_argument("--port", type=int, default=None, help="the TV's SSH port (found or asked for if left out; alvidaa's notes use 2222, the test TV used 8009)")
    p.add_argument("--user", default="root")
    p.add_argument("--hostkey", default=None, help="PuTTY only: the TV's host key fingerprint, if plink has not seen this TV before")
    p.add_argument("--from", dest="source", default=None, help="the folder holding the built files (default: prebuilt/ beside this script's folder)")
    p.add_argument("--launcher-from", default=None, help="a copy of the vidaa-retro project, to take the launcher service from on a TV that has none")
    p.add_argument("--tile", dest="tile", action="store_true", default=None, help="set up the Home-screen tile without asking")
    p.add_argument("--no-tile", dest="tile", action="store_false", help="leave the Home-screen tile out without asking")
    p.add_argument("--no-launcher", action="store_true",
                   help="set up the page and the tile without any launcher service, for a TV where you start the relay another way: "
                        "nothing of a launcher is read, installed or changed, and the page gets no launcher token")
    p.add_argument("--check-only", action="store_true", help="run the checks and stop: nothing is installed or copied")
    p.add_argument("--yes", action="store_true", help="do not ask; take the default answer everywhere (it never restarts the TV)")
    p.add_argument("--uninstall", action="store_true", help="remove what this script installed, and put back what it replaced")
    p.add_argument("--trial", action="store_true",
                   help="for testing this installer: install under other names (folder, tile, launcher entry) beside an existing Live TV HDHR, "
                        "which is left alone. The trial copy is not for watching; take it off again with --trial --uninstall")
    a = p.parse_args()
    if a.trial:
        # Everything this script names on the TV gets a name of its own, so that a first-time install can be
        # tried on a TV that already has Live TV HDHR. The programs themselves still look in /APPS/hdhr when run,
        # so the trial tile is not for watching: it is there to prove the installing and the removing.
        global HOME, LIST, PAGES, TILE_ID, TILE_TITLE, LAUNCH_KEY, LAUNCH_LINE, LEFTOVERS, PROGRAMS
        PROGRAMS = [(n, r.replace(HOME, "/APPS/hdhr-trial"), t) for n, r, t in PROGRAMS]
        HOME = "/APPS/hdhr-trial"
        LIST = HOME + "/installed.txt"
        PAGES = "/var/local/hdhr-trial"
        TILE_ID, TILE_TITLE = "hdhr-trial", "Live TV HDHR (installer trial)"
        LAUNCH_KEY = "hdhrtrial"
        LAUNCH_LINE = "hdhrtrial=Launcher-hdhrtrial auto 18556 10"
        LEFTOVERS = [HOME + "/hdhomerun.addr"]
        print("TRIAL: installing under other names (%s, tile \"%s\"). An existing Live TV HDHR is not touched.\n" % (HOME, TILE_TITLE))

    # Anything not given is asked for. The address, the port and where the key is (never the key itself)
    # are remembered in a small file in your home folder, and offered as the answer next time.
    import json
    memory = os.path.join(os.path.expanduser("~"), ".vidaa-hdhr-installer.json")
    last = {}
    try:
        # the file had another name while the project was called vidaa-livetv: still read, once
        earlier = os.path.join(os.path.expanduser("~"), ".vidaa-" + "livetv-installer.json")
        last = json.load(open(memory if os.path.exists(memory) or not os.path.exists(earlier) else earlier, encoding="utf-8"))
        if not isinstance(last, dict):
            last = {}
    except (OSError, ValueError):
        pass

    def question(text, default):
        if a.yes:
            return default or ""
        try:
            answer = input("%s%s: " % (text, " [%s]" % default if default else "")).strip()
        except EOFError:
            answer = ""
        return answer or default or ""

    if not a.tv or not a.key:
        print("Live TV HDHR installer. It needs to know where your TV is and which key opens its root SSH.")
        print("(Your TV must already be rooted: see \"Quick start\" in README.md.)\n")
    if not a.tv:
        a.tv = question("The TV's address on your network (the TV shows it under Settings > Network)", last.get("tv"))
        if not a.tv:
            stop("The TV's address is needed. Give it with --tv, or answer the question.")
    if not a.key:
        a.key = typed_path(question("The private key file for the TV's root SSH (OpenSSH, or a PuTTY .ppk)", last.get("key")))
        if not a.key:
            stop("The key file is needed. Give it with --key, or answer the question.")
    if not os.path.isfile(a.key):
        stop("There is no file at %s. Check the path to your key." % a.key)
    if a.port is None and last.get("tv") == a.tv and isinstance(last.get("port"), int):
        a.port = last["port"]
    source = os.path.abspath(a.source) if a.source else os.path.join(REPO, "prebuilt")
    if not a.uninstall and not a.check_only:
        missing = [f for f in [x[0] for x in PROGRAMS] + [PAGE, ICON] if not os.path.isfile(os.path.join(source, f))]
        if missing:
            stop("These built files are not in %s: %s\nUse the installer zip from a release, or build them first: see docs/building.md." % (source, ", ".join(missing)))
        if "@TOKEN@" not in open(os.path.join(source, PAGE), encoding="utf-8").read():
            stop("%s in %s has no @TOKEN@ placeholder, so it is not the page this installer expects." % (PAGE, source))
    if a.port is None:
        import socket
        open_ports = []
        for candidate in (2222, 8009):          # alvidaa's notes, and the test TV
            try:
                socket.create_connection((a.tv, candidate), timeout=3).close()
                open_ports.append(candidate)
            except OSError:
                pass
        if len(open_ports) == 1:
            a.port = open_ports[0]
            print("SSH port: %d answers on the TV, so that is used (give --port to choose another)." % a.port)
        else:
            if open_ports:
                print("Ports %s both answer on the TV." % " and ".join(str(x) for x in open_ports))
            else:
                print("Neither of the usual SSH ports (2222, 8009) answers on %s. Is the address right and the TV on?" % a.tv)
            answer = question("Which port is the TV's SSH on?", str(open_ports[0] if open_ports else 2222))
            a.port = int(answer) if answer.isdigit() else (open_ports[0] if open_ports else 2222)

    tv = TV(a)
    print("Connecting to %s@%s on port %d with %s ..." % (a.user, a.tv, a.port, tv.kind))
    rc, out, err = tv.run("echo connected")
    if "connected" not in out:
        hint = ""
        if tv.putty and "host key" in err.lower():
            hint = ("\nplink has not seen this TV before. Connect once with PuTTY and accept the TV's key, or pass its\n"
                    "fingerprint with --hostkey.")
        elif "UNPROTECTED PRIVATE KEY" in err or "bad permissions" in err:
            hint = ("\nssh will not use a key file that other users of this computer can read. Make it yours alone:\n"
                    "  chmod 600 '%s'" % a.key)
        elif "Permission denied" in err:
            hint = "\nThe TV refused the key. Check that it is the private key for this TV's root user."
        elif "refused" in err or "timed out" in err.lower():
            hint = "\nCheck the address and the port (--port), and that the TV is on."
        stop("Could not connect:\n%s%s" % (err.strip() or "(no message)", hint))
    print("Connected.")
    try:
        with open(memory, "w", encoding="utf-8") as f:
            json.dump({"tv": a.tv, "port": a.port, "key": os.path.abspath(a.key)}, f)
    except OSError:
        pass

    if a.uninstall:
        uninstall(tv, a.yes)
        return
    busy, diffs = check(tv)
    if a.check_only:
        find_hdhomerun()
        print("\nChecks finished. Nothing was installed or copied (--check-only).")
        return
    if busy:
        stop("Live TV HDHR is running on the TV now (the BUSY line). Leave it with Back on the remote, wait ten\n"
             "seconds for its relay to stop, then run this again. Nothing was installed.")
    if diffs and not ask("\nThis TV differs from the test TV in %d way(s) (the DIFF lines). Carry on?" % diffs, True, a.yes):
        stop("Stopped at your request. Nothing was installed.")
    find_hdhomerun()
    install(tv, a, source)
    bad = starts(tv)
    if bad:
        stop("%d program(s) did not start: see the FAIL lines above. The tile was not set up.\n"
             "`%s installer/install.py --uninstall` puts back what was there before." % (bad, PY))
    tiled = tile(tv, a, source)
    print("\nFinished. Live TV HDHR is on the TV%s." % ("" if tiled else ", without its Home-screen tile"))
    if a.no_launcher and tiled:
        port = LAUNCH_LINE.split()[2]
        print("""
No launcher was set up (--no-launcher), so nothing on the TV starts Live TV HDHR's relay yet. That part is yours:
  - The tile's page only shows pictures while the relay is running on the TV. Have this started as root,
    by whatever means your TV has, each time the tile is opened, or keep it running:
        %s/hdhr-relay auto %s <idle seconds>
  - <idle seconds> is how long the relay waits with no page calling it before it stops by itself. A relay
    started with a short time (the launcher uses 10) has to be started again for every viewing; a long
    time keeps it there between viewings.
  - The page waits several seconds for the relay after it opens. If none answers it says that Live TV HDHR
    could not start because its relay is not running: open the tile again once it is.""" % (HOME, port))
    print("""
On the TV: open the Live TV HDHR tile. It finds the HDHomeRun by itself and starts on the last channel watched.
  Channel up/down                  next and previous channel
  Number buttons, then OK          go to a channel
  OK                               channel list
  Red                              help: every button, on the TV
  Back                             leave
Volume and mute are the TV's own.
To take it off again:  %s installer/install.py --uninstall   (it remembers your TV and key)""" % PY)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("\nStopped. Files already copied stay where they are; run again to carry on, or use --uninstall.")
        sys.exit(1)
