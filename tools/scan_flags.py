"""What does a broadcast say about itself: interlaced or whole frames?

    python tools/scan_flags.py <recording.ts> [more.ts ...]

Reads a transport stream recording (a few seconds of http://<HDHomeRun>:5004/auto/v<channel>) and counts
what the video stream states, picture by picture:

  H.264   the sequence header's "frames only" flag; whether each picture is coded as a frame or as two
          fields; and the "picture structure" note that says how a frame is meant to be shown (as one
          whole frame, or as two fields one after the other)
  MPEG-2  the sequence's "progressive sequence" flag; each picture's structure; and its
          "progressive frame" flag

This is only what the stream claims. Whether the claim is true (the two fields really being one moment)
is what tools/rec.py's cadence file measures on the decoded pictures.
Not for a release: a checking tool.
"""
import collections
import sys


class Bits:
    def __init__(self, data):
        self.d, self.p = data, 0

    def u(self, n):
        v = 0
        for _ in range(n):
            byte = self.d[self.p >> 3] if (self.p >> 3) < len(self.d) else 0
            v = (v << 1) | ((byte >> (7 - (self.p & 7))) & 1)
            self.p += 1
        return v

    def ue(self):
        z = 0
        while self.u(1) == 0 and z < 32:
            z += 1
        return (1 << z) - 1 + (self.u(z) if z else 0)

    def se(self):
        k = self.ue()
        return (k + 1) // 2 if k & 1 else -(k // 2)


def video_payload(path):
    """The elementary video stream out of a transport stream: (codec kind, bytes)."""
    data = open(path, "rb").read()
    start = next(i for i in range(188) if data[i] == 0x47 and data[i + 188] == 0x47 and data[i + 376] == 0x47)
    pmt_pid, vpid, kind, out = None, None, None, bytearray()
    for k in range(start, len(data) - 187, 188):
        p = data[k:k + 188]
        if p[0] != 0x47:
            continue
        pid = ((p[1] & 0x1F) << 8) | p[2]
        pusi = p[1] & 0x40
        off = 4 + ((1 + p[4]) if p[3] & 0x20 else 0)
        if not (p[3] & 0x10) or off >= 188:
            continue
        body = p[off:]
        if pid == 0 and pusi and pmt_pid is None:
            s = body[1 + body[0]:]
            i = 8
            while i + 4 <= 3 + (((s[1] & 0x0F) << 8) | s[2]) - 4:
                if (s[i] << 8) | s[i + 1]:
                    pmt_pid = ((s[i + 2] & 0x1F) << 8) | s[i + 3]
                    break
                i += 4
        elif pid == pmt_pid and pusi and vpid is None:
            s = body[1 + body[0]:]
            end = 3 + (((s[1] & 0x0F) << 8) | s[2]) - 4
            i = 12 + (((s[10] & 0x0F) << 8) | s[11])
            while i + 5 <= end:
                st, epid = s[i], ((s[i + 1] & 0x1F) << 8) | s[i + 2]
                if st in (0x1B, 0x02, 0x01) and vpid is None:
                    vpid, kind = epid, "H.264" if st == 0x1B else "MPEG-2"
                i += 5 + (((s[i + 3] & 0x0F) << 8) | s[i + 4])
        elif pid == vpid:
            if pusi and body[:3] == b"\x00\x00\x01":
                body = body[9 + body[8]:]
            out += body
    return kind, bytes(out)


def units(es):
    """Pieces between start codes: (first byte, the rest)."""
    i = es.find(b"\x00\x00\x01")
    while i >= 0:
        j = es.find(b"\x00\x00\x01", i + 3)
        yield es[i + 3:j if j >= 0 else len(es)]
        i = j


def unescape(b):
    return b.replace(b"\x00\x00\x03", b"\x00\x00")


def scan_h264(es):
    c = collections.Counter()
    sps = {}
    for nal in units(es):
        if not nal:
            continue
        t = nal[0] & 0x1F
        if t == 7:
            b = Bits(unescape(nal[1:]))
            profile = b.u(8)
            b.u(16)
            b.ue()
            chroma = 1
            if profile in (100, 110, 122, 244, 44, 83, 86, 118, 128, 138):
                chroma = b.ue()
                if chroma == 3:
                    b.u(1)
                b.ue(); b.ue(); b.u(1)
                if b.u(1):
                    for i in range(8 if chroma != 3 else 12):
                        if b.u(1):
                            last = nxt = 8
                            for _ in range(16 if i < 6 else 64):
                                if nxt:
                                    nxt = (last + b.se()) % 256
                                last = nxt or last
            sps["log2_frame_num"] = b.ue() + 4
            poc = b.ue()
            if poc == 0:
                b.ue()
            elif poc == 1:
                b.u(1); b.se(); b.se()
                for _ in range(b.ue()):
                    b.se()
            b.ue(); b.u(1)
            wmb, hmap = b.ue() + 1, b.ue() + 1
            sps["frames_only"] = b.u(1)
            sps["mbaff"] = 0 if sps["frames_only"] else b.u(1)
            sps["size"] = "%dx%d" % (wmb * 16, hmap * 16 * (2 - sps["frames_only"]))
            b.u(1)
            if b.u(1):
                b.ue(); b.ue(); b.ue(); b.ue()
            sps["pic_struct_present"], sps["delays"], sps["cpb_len"], sps["dpb_len"] = 0, 0, 0, 0
            if b.u(1):                                   # the "usability" part
                if b.u(1) and b.u(8) == 255:
                    b.u(32)
                if b.u(1):
                    b.u(1)
                if b.u(1):
                    b.u(4)
                    if b.u(1):
                        b.u(24)
                if b.u(1):
                    b.ue(); b.ue()
                if b.u(1):
                    b.u(32); b.u(32); b.u(1)
                for _ in range(2):                       # two sets of buffer figures may follow
                    if b.u(1):
                        sps["delays"] = 1
                        n = b.ue() + 1
                        b.u(8)
                        for _ in range(n):
                            b.ue(); b.ue(); b.u(1)
                        b.u(5)
                        sps["cpb_len"], sps["dpb_len"] = b.u(5) + 1, b.u(5) + 1
                        b.u(5)
                if sps["delays"]:
                    b.u(1)
                sps["pic_struct_present"] = b.u(1)
            c["sequence header: " + ("frames only" if sps["frames_only"] else "fields allowed" + (", mixed within a frame allowed" if sps["mbaff"] else ""))] += 1
        elif t in (1, 5) and sps:
            b = Bits(unescape(nal[1:40]))
            if b.ue() != 0:
                continue                                 # not the first slice of its picture
            b.ue(); b.ue()
            b.u(sps["log2_frame_num"])
            field = 0 if sps["frames_only"] else b.u(1)
            c["picture coded as " + ("a single field" if field else "a frame")] += 1
        elif t == 6 and sps and sps.get("pic_struct_present"):
            d = unescape(nal[1:])
            i = 0
            while i + 2 < len(d):
                pt = 0
                while d[i] == 255:
                    pt += 255; i += 1
                pt += d[i]; i += 1
                ps = 0
                while d[i] == 255:
                    ps += 255; i += 1
                ps += d[i]; i += 1
                if pt == 1:
                    b = Bits(d[i:i + ps])
                    if sps["delays"]:
                        b.u(sps["cpb_len"]); b.u(sps["dpb_len"])
                    s = b.u(4)
                    names = {0: "one whole frame", 1: "a top field", 2: "a bottom field", 3: "two fields, top first", 4: "two fields, bottom first",
                             5: "three fields", 6: "three fields", 7: "a frame shown twice", 8: "a frame shown three times"}
                    c["to be shown as " + names.get(s, "code %d" % s)] += 1
                i += ps
    return sps.get("size", "?"), c


def scan_mpeg2(es):
    c = collections.Counter()
    size = "?"
    for u in units(es):
        if not u:
            continue
        if u[0] == 0xB3 and len(u) > 4:
            size = "%dx%d" % ((u[1] << 4) | (u[2] >> 4), ((u[2] & 15) << 8) | u[3])
        elif u[0] == 0xB5 and len(u) > 5:
            ext = u[1] >> 4
            if ext == 1:
                c["sequence: " + ("progressive (whole frames only)" if u[2] & 0x08 else "interlaced allowed")] += 1
            elif ext == 8:
                structure = u[3] & 3
                tff, prog = (u[4] >> 7) & 1, (u[5] >> 7) & 1
                c["picture coded as " + {1: "a top field", 2: "a bottom field", 3: "a frame"}.get(structure, "?")] += 1
                if structure == 3:
                    c["frame marked " + ("progressive (one moment)" if prog else "interlaced, %s field first" % ("top" if tff else "bottom"))] += 1
    return size, c


for path in sys.argv[1:]:
    kind, es = video_payload(path)
    size, counts = (scan_h264 if kind == "H.264" else scan_mpeg2)(es)
    print("%s: %s %s, %.1f MB of video" % (path.replace("\\", "/").split("/")[-1], kind, size, len(es) / 1e6))
    for name, count in sorted(counts.items()):
        print("   %5d  %s" % (count, name))
