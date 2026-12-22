#!/usr/bin/env python3
"""A pretend relay for trying the native app on a PC: python3 fake_relay.py <port> <log file>
Made-up channels and programmes. Channel 5 is refused (tuners busy), 6 ends at once, 7 says it is 4:3."""
import json, sys, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
LOG = open(sys.argv[2], "w", buffering=1)
NAMES = ["One HD", "One", "Two HD", "Two Comedy", "Busy", "Broken", "Old Films", "News 24", "Kids", "Très Long Channel Name That Goes On And On And On", "Shopping", "Sport HD", "Nature", "Music FM"]
def lineup():
    out = [{"GuideNumber": str(i + 1), "GuideName": n, "VideoCodec": "H264" if "HD" in n else "MPEG2", "AudioCodec": "AC3", **({"HD": 1} if "HD" in n else {})} for i, n in enumerate(NAMES)]
    out[-1] = {"GuideNumber": "200", "GuideName": "Music FM", "VideoCodec": "None", "AudioCodec": "MPEG"}
    return out + [{"GuideNumber": "300", "GuideName": "Locked", "VideoCodec": "H264", "DRM": 1}]
def prog(title, start, mins, text=""):
    return {"title": title, "text": text, "start": int(start), "duration": mins * 60, "rating": 0}
class H(BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def answer(self, body, status=200):
        b = (body if isinstance(body, str) else json.dumps(body)).encode()
        self.send_response(status); self.send_header("Connection", "close"); self.end_headers(); self.wfile.write(b)
    def do_GET(self):
        p, t = self.path, time.time()
        if p not in ("/status", "/subs"): LOG.write(p + "\n")
        half = t - t % 1800
        if p == "/status": self.answer("hdhr-relay for 192.0.2.10, nothing is being watched\n")
        elif p == "/lineup.json": self.answer(lineup())
        elif p == "/discover.json": self.answer({"DeviceID": "10000000", "DeviceAuth": "made+up/key="})
        elif p.startswith("/sd/"):
            n = p[4:].split("?")[0]
            if n == "5": return self.answer("all tuners in use", 503)
            self.send_response(200); self.send_header("Connection", "close"); self.end_headers()
            try:
                if n == "6": time.sleep(.2); return
                while True: self.wfile.write(b"x" * 1000); self.wfile.flush(); time.sleep(.2)
            except OSError: LOG.write("closed " + n + "\n")
        elif p.startswith("/nownext/"):
            n = p[9:]
            self.answer({} if n in ("11",) else {"now": prog("The Evening Programme on " + n, half, 30), "next": prog("What Follows — “Special”", half + 1800, 60)})
        elif p.startswith("/schedule/"):
            self.answer({"events": [] if p.endswith("/8") else [prog("Programme number %d, a fairly ordinary title" % i, half + i * 1800, 30,
                "In this episode a great deal happens to people who did not expect it, and the consequences are followed at length until every one of them has learned something. " * (1 + i % 3)) for i in range(20)]})
        elif p == "/tuners.json": self.answer([{"Resource": "tuner0", "VctNumber": "1", "SignalStrengthPercent": 90, "SignalQualityPercent": 95, "SymbolQualityPercent": 100}])
        elif p == "/reception": self.answer({"channel": "1", "minute": 3, "total": 9})
        elif p == "/shape": self.answer({"shape": 43 if [x for x in open(sys.argv[2]) if x.startswith("/sd/")][-1].startswith("/sd/7") else 169})
        elif p == "/tracks": self.answer({"tracks": [{"kind": 0, "lang": "eng"}, {"kind": 3, "lang": "eng"}]})
        elif p == "/subs": self.answer({"seq": 4, "sub": {"pts": 1, "lines": [{"row": 20, "col": 6, "tall": 1, "colour": 3, "text": "I never said it was easy."}, {"row": 22, "col": 9, "tall": 1, "colour": 7, "text": "No, you did not."}]}})
        elif p == "/devices.json": self.answer({"current": "192.0.2.10", "devices": [{"name": "HDHR5-4DT", "address": "192.0.2.10", "tuners": 4}, {"name": "HDHR3-DT", "address": "192.0.2.11", "tuners": 2}]})
        elif p.startswith("/device/"): self.answer("ok")
        elif p.startswith("/mp/state"): self.answer({"state": "playing"})
        elif p.startswith("/mp/"): self.answer({"ok": True})
        else: self.answer("no", 404)
ThreadingHTTPServer(("127.0.0.1", int(sys.argv[1])), H).serve_forever()
