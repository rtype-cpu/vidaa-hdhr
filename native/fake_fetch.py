#!/usr/bin/env python3
"""A pretend hdhr-fetch: a made-up guide for channels 1 to 3 and drawn logos. Logo 2 is not a picture, 3 is missing.
Logs what was asked to $FETCH_LOG."""
import json, os, struct, sys, time, zlib
def png(w, h, rgb):
    def part(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    rows = b"".join(b"\0" + b"".join(bytes(rgb) + bytes([255 if (x - w / 2) ** 2 / (w / 2) ** 2 + (y - h / 2) ** 2 / (h / 2) ** 2 < 1 else 0]) for x in range(w)) for y in range(h))
    return b"\x89PNG\r\n\x1a\n" + part(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) + part(b"IDAT", zlib.compress(rows)) + part(b"IEND", b"")
t = int(time.time()); half = t - t % 1800
def guide():
    out = []
    for n in ("1", "2", "3", "7"):
        g = [{"StartTime": half + i * 1800, "EndTime": half + i * 1800 + 1800, "Title": "Service programme %d on %s" % (i, n), "EpisodeNumber": "S02E%02d" % i, "EpisodeTitle": "The One About It",
              "Synopsis": "A description from the service, long enough to need a second line on the screen when it is drawn there. " * 3} for i in range(12)]
        out.append({"GuideNumber": n, "GuideName": "x", "Guide": [] if n == "7" else [{"StartTime": "odd"}, 5] + g, "ImageURL": "https://img.example/%s.png" % n if n != "7" else "http://not-secure/7.png"})
    return json.dumps(out).encode()
for line in sys.stdin:
    url, path = line.split()
    open(os.environ["FETCH_LOG"], "a").write(url + "\n")
    data = guide() if "/api/guide" in url else png(360, 270, (230, 60, 40)) if url.endswith("/1.png") else b"not a picture" if url.endswith("/2.png") else None
    if data: open(path, "wb").write(data)
    print(1 if data else 0, flush=True)
