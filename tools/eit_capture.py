"""Records only the programme-information packets (PID 0x12) and the clock (0x14) of whole broadcast
frequencies from an HDHomeRun, with a note of how much had arrived after each second. The pictures and
sound are thrown away as they arrive, so a two-minute recording is a few megabytes, not hundreds.

    python tools/eit_capture.py <HDHomeRun address> <seconds> <output folder> [channel number ...]

With no channel numbers it takes one channel of each network it recognises by name in the HDHomeRun's
list (ABC, SBS, 7, 9, 10). It reads two frequencies at a time, so it borrows two of the tuners.
Each frequency gives <frequency>.ts (188-byte packets) and <frequency>.idx (one line a second: seconds,
bytes written so far), for tools/eit_test.c to read back as if live.

The recordings hold broadcasters' programme listings: do not commit them.
"""
import json
import os
import sys
import threading
import time
import urllib.request

host, seconds, out = sys.argv[1], float(sys.argv[2]), sys.argv[3]
picked = sys.argv[4:]
os.makedirs(out, exist_ok=True)
lineup = json.loads(urllib.request.urlopen("http://%s/lineup.json?tuning" % host, timeout=10).read())
by_number = {c["GuideNumber"]: c for c in lineup}
if not picked:
    for want in ("ABC TV", "SBS ONE", "7 ", "9", "10"):
        for c in lineup:
            name = c.get("GuideName", "")
            if (name == want or (want.endswith(" ") and name.startswith(want)) or name.startswith(want + " ") or name == want.strip()) and c.get("VideoCodec"):
                picked.append(c["GuideNumber"])
                break
jobs = []
for n in picked:
    c = by_number[n]
    if c["Frequency"] not in [j[0] for j in jobs]:
        jobs.append((c["Frequency"], n, c.get("GuideName", "")))


def capture(freq, number, name):
    path = os.path.join(out, "%d" % freq)
    r = urllib.request.urlopen("http://%s:5004/auto/ch%d" % (host, freq), timeout=15)
    began, written, next_mark, rest = time.time(), 0, 1.0, b""
    with open(path + ".ts", "wb") as f, open(path + ".idx", "w") as idx:
        idx.write("# %d Hz, channel %s %s\n" % (freq, number, name))
        while time.time() - began < seconds:
            d = r.read(188 * 512)
            if not d:
                break
            d = rest + d
            usable = len(d) - len(d) % 188
            rest = d[usable:]
            keep = bytearray()
            for i in range(0, usable, 188):
                if d[i] == 0x47 and d[i + 1] & 0x1F == 0 and d[i + 2] in (0x12, 0x14):
                    keep += d[i:i + 188]
            f.write(keep)
            written += len(keep)
            while time.time() - began >= next_mark:
                idx.write("%d %d\n" % (next_mark, written))
                next_mark += 1.0
    r.close()
    print("%d Hz (channel %s %s): %.1f MB of programme information in %.0f s" % (freq, number, name, written / 1e6, time.time() - began))


for k in range(0, len(jobs), 2):
    threads = [threading.Thread(target=capture, args=j) for j in jobs[k:k + 2]]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
