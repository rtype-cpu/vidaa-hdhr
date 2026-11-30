"""Times channel starts on the TV without anyone at the screen: asks a test copy of the relay for a channel,
holds the request a few seconds, then reads the start-up marks the relay and the helper wrote to the log.

    python tools/start_times.py <ssh key> <channel query> [<channel query> ...]

A channel query is what follows /sd/ in the relay's address, for example
    "20?size=1080&direct=1&hw=1"        (HD)
    "2?size=1080&direct=1&hw=1&codec=mpeg2"
Needs TV_HOST, and a relay reachable on this PC's port 18557 (RELAY_PORT), for example
    ssh -L 18557:127.0.0.1:18599 root@<tv> '/APPS/hdhr/hdhr-relay auto 18599 8 & sleep 120'
Take the turn marker first; this plays channels (sound comes from the TV).
Not for a release: a checking tool.
"""
import os
import re
import subprocess
import sys
import time

key, queries = sys.argv[1], sys.argv[2:]
host = os.environ["TV_HOST"]
ssh = ["ssh", "-i", key, "-p", os.environ.get("TV_SSH_PORT", "8009"), "-o", "ConnectTimeout=8"]
port = int(os.environ.get("RELAY_PORT", "18557"))
def secs(stamp):
    h, m, s = stamp.split(":")
    return int(h) * 3600 + int(m) * 60 + float(s)


for q in queries:
    # the held-open request is the viewer; curl is used because it copes with a stream that never ends
    r = subprocess.run(["curl", "-s", "-m", "8", "-o", os.devnull, "-w", "%{http_code}", "http://127.0.0.1:%d/sd/%s" % (port, q)], capture_output=True)
    if r.stdout.decode().strip() != "200":
        print("channel %s: the relay answered %s" % (q.split("?")[0], r.stdout.decode().strip()))
        time.sleep(2)
        continue
    time.sleep(2.5)
    log = subprocess.run(ssh + ["root@" + host, "cat /tmp/hdhr-direct.log"], capture_output=True).stdout.decode(errors="replace")
    marks = re.findall(r"note (\d\d:\d\d:\d\d\.\d+) (start: [^\r\n]*|started: [^\r\n]*|picture rate[^\r\n]*)", log)
    first = re.search(r"relay: note (\d\d:\d\d:\d\d\.\d+) start: the HDHomeRun began sending (\d+) ms after the request; starting the helper and converter (\d+) ms", log)
    print("channel %s" % q.split("?")[0])
    if not first:
        print("   no start line in the log")
        continue
    base = secs(first.group(1)) - int(first.group(3)) / 1000.0      # the moment of the request, by the TV's clock
    print("   %6d ms  the HDHomeRun begins sending" % int(first.group(2)))
    print("   %6d ms  helper and converter started" % int(first.group(3)))
    for stamp, text in marks:
        if "HDHomeRun began" in text:
            continue
        print("   %6.0f ms  %s" % ((secs(stamp) - base) * 1000.0, text.replace("start: ", "")[:70]))
