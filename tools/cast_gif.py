#!/usr/bin/env python3
"""Paint a zero_cast recording as an animated GIF (the README's demos).

    tools/cast_gif.py site/casts/tabs.cast site/demos/tabs.gif [--scale 1]

Cells are drawn, not screenshotted: a JetBrains Mono glyph per cell, box and
block characters drawn as geometry so borders meet, inside a window frame,
with the key being pressed shown as a caption. Needs Pillow.
"""
import argparse, os, sys
from PIL import Image, ImageDraw, ImageFont

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cast import load, ATTR_BOLD, ATTR_DIM, ATTR_ITALIC, ATTR_UNDER, ATTR_STRIKE

FONT_DIRS = ["/usr/share/fonts/TTF", "/usr/share/fonts/truetype/jetbrains-mono", "/usr/share/fonts/noto",
             "/usr/share/fonts/truetype/dejavu", "/usr/share/fonts/noto-cjk", "/usr/share/fonts/OTF"]
FACES = {  # (regular, bold, italic, bold italic) -- the first that exists
    "main": [("JetBrainsMonoNerdFontMono-Regular.ttf", "JetBrainsMonoNerdFontMono-Bold.ttf",
              "JetBrainsMonoNerdFontMono-Italic.ttf", "JetBrainsMonoNerdFontMono-BoldItalic.ttf"),
             ("JetBrainsMono-Regular.ttf", "JetBrainsMono-Bold.ttf", "JetBrainsMono-Italic.ttf",
              "JetBrainsMono-BoldItalic.ttf"),
             ("DejaVuSansMono.ttf", "DejaVuSansMono-Bold.ttf", "DejaVuSansMono-Oblique.ttf",
              "DejaVuSansMono-BoldOblique.ttf")],
    "fallback": ["DejaVuSansMono.ttf", "NotoSansSymbols2-Regular.ttf", "NotoSansSymbols-Regular.ttf",
                 "NotoSansCJK-Regular.ttc", "NotoSansMono-Regular.ttf"],
}
CHROME = {"frame": "#11111b", "bar": "#181825", "edge": "#313244", "title": "#7f849c",
          "dots": ("#f38ba8", "#f9e2af", "#a6e3a1"), "key_bg": "#cba6f7", "key_fg": "#11111b"}


def find(name):
    for d in FONT_DIRS:
        p = os.path.join(d, name)
        if os.path.exists(p): return p
    return None


class Painter:
    def __init__(self, size, fg, bg):
        faces = next((f for f in FACES["main"] if find(f[0])), None)
        if not faces: raise SystemExit("cast_gif: no monospace font found")
        self.fonts = [ImageFont.truetype(find(f) or find(faces[0]), size) for f in faces]
        self.fallbacks = [ImageFont.truetype(p, size) for p in map(find, FACES["fallback"]) if p]
        asc, desc = self.fonts[0].getmetrics()
        self.cw = round(self.fonts[0].getlength("M"))
        self.ch = round((asc + desc) * 1.18)
        self.base = (self.ch - (asc + desc)) // 2
        self.fg, self.bg = fg, bg
        self._has = {}
        self._notdef = {}

    def font_for(self, ch, style):
        f = self.fonts[style]
        if self.has(f, ch): return f
        for fb in self.fallbacks:
            if self.has(fb, ch): return fb
        return f

    def has(self, font, ch):
        k = (id(font), ch)
        if k not in self._has:
            if id(font) not in self._notdef:
                self._notdef[id(font)] = bytes(font.getmask("\U000effff"))
            m = font.getmask(ch)
            self._has[k] = m.getbbox() is not None and bytes(m) != self._notdef[id(font)]
        return self._has[k]

    # box drawing / blocks as geometry: a font's glyph doesn't fill a taller cell
    def box(self, d, ch, x, y, color):
        w, h = self.cw, self.ch
        cx, cy = x + w // 2, y + h // 2
        t = max(1, round(self.cw / 9))
        L = {"─": "lr", "━": "lr", "│": "ud", "┃": "ud", "┌": "rd", "┐": "ld", "└": "ru", "┘": "lu",
             "├": "udr", "┤": "udl", "┬": "lrd", "┴": "lru", "┼": "lrud", "╭": "rd", "╮": "ld", "╰": "ru",
             "╯": "lu", "╴": "l", "╶": "r", "╵": "u", "╷": "d"}
        if ch in L:
            s = L[ch]
            if ch in "╭╮╰╯":  # rounded: a quarter arc
                r = min(w, h) // 2
                box = {"╭": (cx, cy, cx + 2 * r, cy + 2 * r, 180, 270), "╮": (cx - 2 * r, cy, cx, cy + 2 * r, 270, 360),
                       "╰": (cx, cy - 2 * r, cx + 2 * r, cy, 90, 180), "╯": (cx - 2 * r, cy - 2 * r, cx, cy, 0, 90)}[ch]
                d.arc(box[:4], box[4], box[5], fill=color, width=t)
                if "r" in s: d.rectangle((cx + r, cy - t // 2, x + w, cy - t // 2 + t - 1), fill=color)
                if "l" in s: d.rectangle((x, cy - t // 2, cx - r, cy - t // 2 + t - 1), fill=color)
                if "d" in s: d.rectangle((cx - t // 2, cy + r, cx - t // 2 + t - 1, y + h), fill=color)
                if "u" in s: d.rectangle((cx - t // 2, y, cx - t // 2 + t - 1, cy - r), fill=color)
                return True
            if "l" in s: d.rectangle((x, cy - t // 2, cx, cy - t // 2 + t - 1), fill=color)
            if "r" in s: d.rectangle((cx, cy - t // 2, x + w - 1, cy - t // 2 + t - 1), fill=color)
            if "u" in s: d.rectangle((cx - t // 2, y, cx - t // 2 + t - 1, cy), fill=color)
            if "d" in s: d.rectangle((cx - t // 2, cy, cx - t // 2 + t - 1, y + h - 1), fill=color)
            return True
        blocks = {"█": (0, 0, 8, 8), "▌": (0, 0, 4, 8), "▐": (4, 0, 8, 8), "▀": (0, 0, 8, 4), "▄": (0, 4, 8, 8),
                  "▏": (0, 0, 1, 8), "▎": (0, 0, 2, 8), "▍": (0, 0, 3, 8), "▋": (0, 0, 5, 8), "▊": (0, 0, 6, 8),
                  "▉": (0, 0, 7, 8), "▁": (0, 7, 8, 8), "▂": (0, 6, 8, 8), "▃": (0, 5, 8, 8), "▅": (0, 3, 8, 8),
                  "▆": (0, 2, 8, 8), "▇": (0, 1, 8, 8), "▔": (0, 0, 8, 1), "▕": (7, 0, 8, 8)}
        if ch in blocks:
            a, b, c, e = blocks[ch]
            d.rectangle((x + w * a // 8, y + h * b // 8, x + w * c // 8 - 1, y + h * e // 8 - 1), fill=color)
            return True
        return False

    def grid(self, grid, cursor, keyframe):
        rows, cols = len(grid), len(grid[0])
        img = Image.new("RGB", (cols * self.cw, rows * self.ch), self.bg)
        d = ImageDraw.Draw(img)
        for r, row in enumerate(grid):
            y = r * self.ch
            for c, (ch, (fg, bg, at)) in enumerate(row):
                if bg: d.rectangle((c * self.cw, y, (c + 1) * self.cw - 1, y + self.ch - 1), fill=bg)
            for c, (ch, (fg, bg, at)) in enumerate(row):
                if not ch or ch == " " and not at & (ATTR_UNDER | ATTR_STRIKE): continue
                x = c * self.cw
                color = fg or self.fg
                if at & ATTR_DIM: color = mix(color, bg or self.bg, 0.45)
                if ch != " " and not self.box(d, ch, x, y, color):
                    style = (1 if at & ATTR_BOLD else 0) + (2 if at & ATTR_ITALIC else 0)
                    f = self.font_for(ch, style)
                    d.text((x, y + self.base), ch, font=f, fill=color)
                if at & ATTR_UNDER: d.line((x, y + self.ch - 3, x + self.cw, y + self.ch - 3), fill=color)
                if at & ATTR_STRIKE: d.line((x, y + self.ch // 2, x + self.cw, y + self.ch // 2), fill=color)
        cr, cc, vis = cursor
        if vis and 0 <= cr < rows and 0 <= cc < cols:  # a beam, as a modern terminal draws it
            x, y = cc * self.cw, cr * self.ch
            d.rectangle((x, y + 2, x + max(2, self.cw // 5) - 1, y + self.ch - 3), fill="#f5e0dc")
        return img


def mix(a, b, t):
    pa, pb = [int(a[i:i + 2], 16) for i in (1, 3, 5)], [int(b[i:i + 2], 16) for i in (1, 3, 5)]
    return "#%02x%02x%02x" % tuple(round(x * (1 - t) + y * t) for x, y in zip(pa, pb))


def framed(p, inner, title, key, scale):
    pad, bar = 2 * p.cw, round(p.ch * 1.7)
    W, H = inner.width + 2 * pad, inner.height + bar + pad
    img = Image.new("RGB", (W, H), p.bg)
    d = ImageDraw.Draw(img)
    d.rectangle((0, 0, W - 1, bar - 1), fill=CHROME["bar"])
    d.line((0, bar - 1, W, bar - 1), fill=CHROME["edge"])
    r = max(4, p.ch // 4)
    for i, col in enumerate(CHROME["dots"]):
        cx = pad + i * (3 * r + 2)
        d.ellipse((cx - r, bar // 2 - r, cx + r, bar // 2 + r), fill=col)
    f = p.fonts[0]
    d.text((W // 2 - f.getlength(title) / 2, (bar - p.ch) // 2 + p.base), title, font=f, fill=CHROME["title"])
    img.paste(inner, (pad, bar))
    if key:
        kf = p.fonts[1]
        faces = [p.font_for(ch, 1) for ch in key]
        tw = sum(f.getlength(ch) for f, ch in zip(faces, key))
        bw, bh = tw + 2 * p.cw, round(p.ch * 1.5)
        x1, y1 = W - pad - bw, H - pad // 2 - bh - p.ch // 2
        d.rounded_rectangle((x1, y1, x1 + bw, y1 + bh), radius=bh // 3, fill=CHROME["key_bg"])
        x = x1 + p.cw
        for f, ch in zip(faces, key):
            d.text((x, y1 + (bh - p.ch) // 2 + p.base), ch, font=f, fill=CHROME["key_fg"])
            x += f.getlength(ch)
    d.rectangle((0, 0, W - 1, H - 1), outline=CHROME["edge"])
    if scale != 1: img = img.resize((round(W * scale), round(H * scale)), Image.LANCZOS)
    return img


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cast"); ap.add_argument("gif")
    ap.add_argument("--size", type=int, default=15, help="font px")
    ap.add_argument("--title", default="")
    ap.add_argument("--scale", type=float, default=1.0)
    ap.add_argument("--hold", type=int, default=2500, help="ms on the last frame")
    ap.add_argument("--poster", help="also write the last frame, bare (no window), as a PNG")
    a = ap.parse_args()
    head, frames, keys = load(a.cast)
    p = Painter(a.size, head["fg"], head["bg"])
    title = a.title or "zero"
    KEY_MS = 1300
    # every frame change, and every caption start/end, is a GIF frame
    times = sorted({f[0] for f in frames} | {k[0] for k in keys} | {k[0] + KEY_MS for k in keys})
    out, durs, fi = [], [], 0
    for n, t in enumerate(times):
        while fi + 1 < len(frames) and frames[fi + 1][0] <= t: fi += 1
        _, grid, cur = frames[fi]
        key = next((k for kt, k in reversed(keys) if kt <= t < kt + KEY_MS), "")
        img = framed(p, p.grid(grid, cur, False), title, key, a.scale)
        nxt = times[n + 1] if n + 1 < len(times) else t + a.hold
        dur = max(20, nxt - t)
        if out and img.tobytes() == out[-1].tobytes():
            durs[-1] += dur
            continue
        out.append(img); durs.append(dur)
    # one palette for the whole film: the colours don't flicker between frames
    pal = Image.new("RGB", (out[0].width, out[0].height * min(len(out), 8)))
    pick = [out[i * len(out) // min(len(out), 8)] for i in range(min(len(out), 8))]
    for i, im in enumerate(pick): pal.paste(im, (0, i * out[0].height))
    pal = pal.quantize(colors=255, method=Image.Quantize.MEDIANCUT)
    q = [im.quantize(palette=pal, dither=Image.Dither.NONE) for im in out]
    os.makedirs(os.path.dirname(os.path.abspath(a.gif)), exist_ok=True)
    q[0].save(a.gif, save_all=True, append_images=q[1:], duration=durs, loop=0, optimize=True, disposal=1)
    print(f"{a.gif}: {len(q)} frames, {sum(durs) / 1000:.1f} s, {os.path.getsize(a.gif) / 1024:.0f} KiB, "
          f"{q[0].width}x{q[0].height}")
    if a.poster:
        _, grid, cur = frames[-1]
        p.grid(grid, (0, 0, False), False).save(a.poster, optimize=True)


if __name__ == "__main__":
    main()
