#!/usr/bin/env python3
"""Read a zero_cast file: maya grid-protocol frames, applied to a cell grid.

    from cast import load
    head, frames = load("tabs.cast")     # frames: [(ms, grid, cursor)]

grid[r][c] = (text, style) with style = (fg, bg, attrs) -- fg/bg an
"#rrggbb" or None for the default. Also: tools/cast.py file.cast [ms]
prints the screen at that time, as text.
"""
import json, struct, sys

ATTR_BOLD, ATTR_DIM, ATTR_ITALIC, ATTR_UNDER, ATTR_STRIKE, ATTR_INVERSE = 1, 2, 4, 8, 16, 32
XTERM16 = ["#282828", "#cc241d", "#98971a", "#d79921", "#458588", "#b16286", "#689d6a", "#a89984",
           "#928374", "#fb4934", "#b8bb26", "#fabd2f", "#83a598", "#d3869b", "#8ec07c", "#ebdbb2"]


def idx256(i):
    if i < 16: return XTERM16[i]
    if i < 232:
        i -= 16
        v = [0, 95, 135, 175, 215, 255]
        return "#%02x%02x%02x" % (v[i // 36], v[i // 6 % 6], v[i % 6])
    g = 8 + (i - 232) * 10
    return "#%02x%02x%02x" % (g, g, g)


class Reader:
    def __init__(self, b, i=0): self.b, self.i = b, i
    def u8(self): v = self.b[self.i]; self.i += 1; return v
    def u16(self): v, = struct.unpack_from("<H", self.b, self.i); self.i += 2; return v
    def u32(self): v, = struct.unpack_from("<I", self.b, self.i); self.i += 4; return v
    def varint(self):
        v = s = 0
        while True:
            x = self.u8(); v |= (x & 0x7f) << s; s += 7
            if x < 0x80: return v
    def color(self):
        k = self.u8()
        if k == 0: return None
        if k in (1, 2): return idx256(self.u8())
        r, g, b = self.u8(), self.u8(), self.u8()
        return "#%02x%02x%02x" % (r, g, b)


def load(path):
    """(head, frames, keys): frames [(ms, grid, cursor)], keys [(ms, text)]."""
    data = open(path, "rb").read()
    nl = data.index(b"\n")
    head = json.loads(data[:nl])
    cols, rows = head["cols"], head["rows"]
    blank = (" ", (None, None, 0))
    grid = [[blank] * cols for _ in range(rows)]
    styles = {}
    cursor = (0, 0, False)
    frames, keys = [], []
    i = nl + 1
    while i + 4 <= len(data):
        ms, = struct.unpack_from("<I", data, i); i += 4
        if data[i:i + 1] == b"K":
            n = data[i + 1]
            keys.append((ms, data[i + 2:i + 2 + n].decode("utf-8", "replace")))
            i += 2 + n
            continue
        assert data[i:i + 3] == b"\x1b_G", "bad frame at %d" % i
        n, = struct.unpack_from("<I", data, i + 3)
        p = Reader(data[i + 7:i + 7 + n])
        i += 7 + n + 2
        ver, typ, flags, _ = p.u8(), p.u8(), p.u8(), p.u8()
        fc, fr, base = p.u16(), p.u16(), p.u16()
        if typ in (1, 2, 4):  # full / resize / clear: a fresh surface
            cols, rows = fc or cols, fr or rows
            grid = [[blank] * cols for _ in range(rows)]
        if flags & 1:
            for _ in range(p.u16()):
                sid = p.u16(); fg = p.color(); bg = p.color(); at = p.u16()
                styles[sid] = (fg, bg, at)
        if typ in (0, 1):
            varint = flags & 0x20
            for _ in range(p.u16()):
                if varint: r, c, ln, sid = p.varint(), p.varint(), p.varint(), p.varint()
                else: r, c, ln, sid = p.u16(), p.u16(), p.u16(), p.u16()
                r += base
                st = styles.get(sid, (None, None, 0))
                # len codepoints of UTF-8 follow
                start = p.i; k = 0
                while k < ln:
                    x = p.b[p.i]
                    p.i += 1 if x < 0x80 else 2 if x < 0xe0 else 3 if x < 0xf0 else 4
                    k += 1
                text = p.b[start:p.i].decode("utf-8", "replace")
                row = grid[r] = list(grid[r])
                for ch in text:
                    if c >= cols: break
                    wide = is_wide(ch)
                    row[c] = (ch, st)
                    if wide and c + 1 < cols: row[c + 1] = ("", st); c += 2
                    else: c += 1
        if flags & 2:
            cursor = (p.u16(), p.u16(), bool(p.u8()))
        frames.append((ms, [list(r) for r in grid], cursor))
    return head, frames, keys


def is_wide(ch):
    o = ord(ch)
    return (0x1100 <= o <= 0x115f or 0x2e80 <= o <= 0xa4cf or 0xac00 <= o <= 0xd7a3 or 0xf900 <= o <= 0xfaff
            or 0xfe30 <= o <= 0xfe4f or 0xff00 <= o <= 0xff60 or 0xffe0 <= o <= 0xffe6 or 0x1f300 <= o <= 0x1faff
            or 0x20000 <= o <= 0x3fffd or o in (0x231a, 0x231b, 0x23e9, 0x23ea, 0x23eb, 0x23ec, 0x23f0, 0x23f3,
                                               0x25fd, 0x25fe, 0x2614, 0x2615, 0x26a1, 0x26aa, 0x26ab, 0x26bd,
                                               0x26be, 0x26c4, 0x26c5, 0x26ce, 0x26d4, 0x26ea, 0x26f2, 0x26f3,
                                               0x26f5, 0x26fa, 0x26fd, 0x2705, 0x270a, 0x270b, 0x2728, 0x274c,
                                               0x274e, 0x2753, 0x2754, 0x2755, 0x2757, 0x2795, 0x2796, 0x2797,
                                               0x27b0, 0x27bf, 0x2b1b, 0x2b1c, 0x2b50, 0x2b55))


if __name__ == "__main__":
    head, frames, keys = load(sys.argv[1])
    at = int(sys.argv[2]) if len(sys.argv) > 2 else frames[-1][0]
    f = max((f for f in frames if f[0] <= at), key=lambda f: f[0])
    print(f"{len(frames)} frames, {frames[-1][0]} ms, keys {' '.join(k for _, k in keys)}; at {f[0]} ms:")
    for row in f[1]: print("".join(ch for ch, _ in row).rstrip())
