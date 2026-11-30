"""Makes a test recording that runs at another picture rate, by rewriting the time stamps of an existing
transport stream recording. The pictures themselves are not touched.

    python tools/ts_retime.py in.ts out.ts [--from 25] [--to 29.97] [--keep-sound]

Why: countries with 50 Hz mains broadcast 25 frames (50 fields) a second, and countries with 60 Hz mains
29.97 interlaced frames or 59.94 whole frames a second. Where only one kind can be received, this makes
a stand-in for the other by stretching the clock of a recording: a 25-a-second recording comes out as
the same pictures 33.4 ms apart instead of 40 ms. It tests the parts of the helper that
depend on the rate (finding the rate, pacing, the display's rate). It does NOT test 480-line pictures or
anything else about how such broadcasts are coded.

By default the sound is left out (its packets are turned into padding), because sound cannot be retimed
this way and would drift away from the pictures; --keep-sound leaves it in, untouched, for a test of what
the helper does when the two disagree.

Works on the PES time stamps (PTS and DTS) of the video stream and on the clock references (PCR) of every
stream. The first time stamp found stays as it is; every other is moved towards or away from it.
"""
import sys

args = [a for a in sys.argv[1:] if not a.startswith("--")]
if len(args) < 2:
    sys.exit(__doc__)
opts = sys.argv[1:]


def opt(name, default):
    return float(opts[opts.index(name) + 1]) if name in opts else default


scale = opt("--from", 25.0) / opt("--to", 30000.0 / 1001.0)
keep_sound = "--keep-sound" in opts
data = bytearray(open(args[0], "rb").read())
start = next(i for i in range(188) if data[i] == 0x47 and data[i + 188] == 0x47 and data[i + 376] == 0x47)


def sections(pid):
    """the first whole section on a PID (enough for the PAT and a PMT that fit one packet)"""
    for i in range(start, len(data) - 187, 188):
        p = data[i:i + 188]
        if (((p[1] & 0x1F) << 8) | p[2]) != pid or not (p[1] & 0x40):
            continue
        off = 4 + ((1 + p[4]) if p[3] & 0x20 else 0)
        off += 1 + p[off]
        return bytes(p[off:])
    return None


pat = sections(0)
pmt_pid = next((((pat[i + 2] & 0x1F) << 8) | pat[i + 3]) for i in range(8, len(pat) - 4, 4) if (pat[i] << 8) | pat[i + 1])
pmt = sections(pmt_pid)
video, sound = set(), set()
i = 12 + (((pmt[10] & 15) << 8) | pmt[11])
end = 3 + (((pmt[1] & 15) << 8) | pmt[2]) - 4
while i + 5 <= end:
    kind, pid = pmt[i], ((pmt[i + 1] & 0x1F) << 8) | pmt[i + 2]
    (video if kind in (0x01, 0x02, 0x1B, 0x24) else sound).add(pid)
    i += 5 + (((pmt[i + 3] & 15) << 8) | pmt[i + 4])

base = None


def moved(t):
    global base
    if base is None:
        base = t
    return (base + int(round(((t - base) & 0x1FFFFFFFF) * scale))) & 0x1FFFFFFFF


def get_ts(b, at):
    return ((b[at] >> 1) & 7) << 30 | b[at + 1] << 22 | (b[at + 2] >> 1) << 15 | b[at + 3] << 7 | b[at + 4] >> 1


def put_ts(b, at, t):
    b[at] = (b[at] & 0xF1) | ((t >> 30) & 7) << 1
    b[at + 1] = (t >> 22) & 255
    b[at + 2] = (b[at + 2] & 1) | ((t >> 15) & 127) << 1
    b[at + 3] = (t >> 7) & 255
    b[at + 4] = (b[at + 4] & 1) | (t & 127) << 1


changed = pcrs = dropped = 0
for i in range(start, len(data) - 187, 188):
    if data[i] != 0x47:
        continue
    pid = ((data[i + 1] & 0x1F) << 8) | data[i + 2]
    if pid in sound and not keep_sound:
        data[i + 1], data[i + 2] = 0x1F, 0xFF            # padding
        data[i + 3] = 0x10 | (data[i + 3] & 15)
        dropped += 1
        continue
    off = i + 4
    if data[i + 3] & 0x20:
        if data[i + 4] and data[i + 5] & 0x10:           # a clock reference: 33 bits of 90 kHz, then 9 bits of 27 MHz
            b = data[i + 6:i + 12]
            t = moved(b[0] << 25 | b[1] << 17 | b[2] << 9 | b[3] << 1 | b[4] >> 7)
            data[i + 6:i + 10] = bytes([(t >> 25) & 255, (t >> 17) & 255, (t >> 9) & 255, (t >> 1) & 255])
            data[i + 10] = ((t & 1) << 7) | 0x7E
            data[i + 11] = 0
            pcrs += 1
        off += 1 + data[i + 4]
    if pid not in video or not (data[i + 1] & 0x40) or not (data[i + 3] & 0x10) or off + 19 > i + 188:
        continue
    if data[off:off + 3] != b"\x00\x00\x01":
        continue
    flags = data[off + 7]
    if flags & 0x80:
        put_ts(data, off + 9, moved(get_ts(data, off + 9)))
        changed += 1
        if flags & 0x40:
            put_ts(data, off + 14, moved(get_ts(data, off + 14)))

open(args[1], "wb").write(data[start:])
print("%s: %d picture time stamps and %d clock references moved (x%.4f); %d sound packets %s" %
      (args[1], changed, pcrs, scale, dropped, "left out" if not keep_sound else "kept"))
