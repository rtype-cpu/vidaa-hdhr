"""Cuts a transport-stream recording into an HLS playlist with segments, for trying a TV's HLS player.

    python tools/ts_to_hls.py <recording.ts> <output folder> [seconds a segment, default 4] [--live]

Segments begin at a picture the decoder can start from (the random-access flag on the video track),
each with the recording's programme tables put in front, so that every one can be played by itself.
Lengths come from the video's own time stamps. Without --live the playlist is a finished one (it ends
with EXT-X-ENDLIST); with --live it is left open, as a broadcast's would be.
Not for a release: a checking tool.
"""
import os
import sys

src, out = sys.argv[1], sys.argv[2]
want = float(sys.argv[3]) if len(sys.argv) > 3 and not sys.argv[3].startswith("--") else 4.0
live = "--live" in sys.argv
d = open(src, "rb").read()
n = len(d) // 188
pat = pmt = None
pmt_pid = video_pid = -1
cuts = []          # (packet number, pts in seconds) where a segment may begin


def pts_of(p, off):
    if p[off:off + 3] != b"\x00\x00\x01" or not p[off + 7] & 0x80:
        return None
    b = p[off + 9:off + 14]
    return (((b[0] >> 1) & 7) << 30 | b[1] << 22 | (b[2] >> 1) << 15 | b[3] << 7 | b[4] >> 1) / 90000.0


for i in range(n):
    p = d[i * 188:(i + 1) * 188]
    if p[0] != 0x47:
        continue
    pid = ((p[1] & 0x1F) << 8) | p[2]
    afc = (p[3] >> 4) & 3
    off = 4 + ((1 + p[4]) if afc & 2 else 0)
    if pid == 0 and (p[1] & 0x40):
        pat = p
        s = p[off + 1 + p[off]:]
        k = 8
        while k + 4 <= 3 + (((s[1] & 15) << 8) | s[2]) - 4:
            if (s[k] << 8) | s[k + 1]:
                pmt_pid = ((s[k + 2] & 0x1F) << 8) | s[k + 3]
                break
            k += 4
    elif pid == pmt_pid and (p[1] & 0x40):
        pmt = p
        s = p[off + 1 + p[off]:]
        ln = 3 + (((s[1] & 15) << 8) | s[2])
        k = 12 + (((s[10] & 15) << 8) | s[11])
        while k + 5 <= ln - 4:
            if s[k] in (0x01, 0x02, 0x1B, 0x24) and video_pid < 0:
                video_pid = ((s[k + 1] & 0x1F) << 8) | s[k + 2]
            k += 5 + (((s[k + 3] & 15) << 8) | s[k + 4])
    elif pid == video_pid and (p[1] & 0x40) and (afc & 2) and p[4] > 0 and (p[5] & 0x40) and pat and pmt and off < 188:
        t = pts_of(p, off)
        if t is not None:
            cuts.append((i, t))
if len(cuts) < 2:
    raise SystemExit("no places to cut were found (video track %d)" % video_pid)
os.makedirs(out, exist_ok=True)
segs = []
start = cuts[0]
for c in cuts[1:] + [(n, None)]:
    if c[1] is None or c[1] - start[1] >= want - 0.05:
        dur = (c[1] - start[1]) if c[1] is not None else (segs[-1][1] if segs else want)
        name = "seg%03d.ts" % len(segs)
        open(os.path.join(out, name), "wb").write(pat + pmt + d[start[0] * 188:c[0] * 188])
        segs.append((name, dur))
        start = c
lines = ["#EXTM3U", "#EXT-X-VERSION:3", "#EXT-X-TARGETDURATION:%d" % int(max(s[1] for s in segs) + 0.999), "#EXT-X-MEDIA-SEQUENCE:0"]
if not live:
    lines.append("#EXT-X-PLAYLIST-TYPE:VOD")
for name, dur in segs:
    lines += ["#EXTINF:%.3f," % dur, name]
if not live:
    lines.append("#EXT-X-ENDLIST")
open(os.path.join(out, "index.m3u8"), "w", newline="\n").write("\n".join(lines) + "\n")
print("%d segments, %.1f s in all, video track %d, %d places to cut" % (len(segs), sum(s[1] for s in segs), video_pid, len(cuts)))
