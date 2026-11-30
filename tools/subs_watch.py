"""Watches the relay's /subs address for 24 seconds and prints each change, to check subtitles without
anyone at the screen. The relay is reached on port 18557 of this PC (an SSH tunnel to a test copy of the
relay on the TV); a channel must be playing through that relay at the same time.

    python tools/subs_watch.py [port, default 18557]

Not for a release: a checking tool.
"""
import json
import sys
import time
import urllib.request

port = int(sys.argv[1]) if len(sys.argv) > 1 else 18557
seen, shown, t0 = -1, 0, time.time()
while time.time() - t0 < 24:
    try:
        d = json.loads(urllib.request.urlopen("http://127.0.0.1:%d/subs" % port, timeout=2).read().decode())
    except Exception:
        time.sleep(0.4)
        continue
    if d.get("seq") != seen:
        seen = d.get("seq")
        lines = d.get("sub", {}).get("lines", [])
        if shown < 10:
            print("   %5.1fs seq %s: %s" % (time.time() - t0, seen,
                  " | ".join("r%d c%d %s" % (l["row"], l["col"], l["text"].strip()) for l in lines) or "(clear)"))
        shown += 1
    time.sleep(0.3)
print("   subtitle changes seen in 24 s:", shown)
