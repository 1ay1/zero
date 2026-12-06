// zero's demo player. Each demo is a recording of the real zero as maya's
// GRID PROTOCOL -- the binary cell frames maya sends a host that paints
// cells itself (tools/zero_cast.cpp writes them) -- and this paints those
// cells on a canvas: one glyph per cell on an exact grid, box drawing and
// blocks drawn as geometry so borders meet, sharp at any size or zoom.
// Not a video: a few KB per demo, and every frame is the real thing.
//
//   <figure class="cast" data-src="casts/tabs.cast.gz" data-title="tabs">
//
// Plays when it scrolls into view, pauses when it leaves; click to pause,
// drag the bar to scrub. With reduced motion it shows the last frame.
(() => {
  "use strict";
  const FONT = '"JetBrains Mono", ui-monospace, "SF Mono", Menlo, Consolas, monospace';
  const SYMBOLS = ', "Noto Sans Symbols 2", "Noto Sans Symbols", "Segoe UI Symbol", "Apple Symbols", "DejaVu Sans Mono", sans-serif';
  const CURSOR = "#f5e0dc";
  const KEY_MS = 1300;
  const XTERM16 = ["#45475a", "#f38ba8", "#a6e3a1", "#f9e2af", "#89b4fa", "#f5c2e7", "#94e2d5", "#bac2de",
                   "#585b70", "#f38ba8", "#a6e3a1", "#f9e2af", "#89b4fa", "#f5c2e7", "#94e2d5", "#a6adc8"];
  const idx256 = i => {
    if (i < 16) return XTERM16[i];
    if (i < 232) { i -= 16; const v = [0, 95, 135, 175, 215, 255]; return rgb(v[(i / 36) | 0], v[((i / 6) | 0) % 6], v[i % 6]); }
    const g = 8 + (i - 232) * 10; return rgb(g, g, g);
  };
  const rgb = (r, g, b) => "#" + ((1 << 24) | (r << 16) | (g << 8) | b).toString(16).slice(1);
  const mix = (a, b, t) => {
    const p = s => [1, 3, 5].map(i => parseInt(s.slice(i, i + 2), 16));
    const [x, y] = [p(a), p(b)];
    return rgb(...x.map((v, i) => Math.round(v * (1 - t) + y[i] * t)));
  };

  // ── the file ──────────────────────────────────────────────────────────
  // head line (JSON), then records: u32 ms · (ESC _ G u32 len payload ESC \ | 'K' u8 len utf8)
  async function fetchCast(url) {
    const res = await fetch(url);
    if (!res.ok) throw new Error(url + ": " + res.status);
    let buf = new Uint8Array(await res.arrayBuffer());
    if (buf[0] === 0x1f && buf[1] === 0x8b) {  // gzip (a server may have undone it already)
      const s = new Blob([buf]).stream().pipeThrough(new DecompressionStream("gzip"));
      buf = new Uint8Array(await new Response(s).arrayBuffer());
    }
    return parse(buf);
  }

  const utf8 = new TextDecoder();
  function parse(b) {
    const nl = b.indexOf(10);
    const head = JSON.parse(utf8.decode(b.subarray(0, nl)));
    const dv = new DataView(b.buffer, b.byteOffset, b.byteLength);
    const frames = [], keys = [];
    let i = nl + 1;
    while (i + 4 <= b.length) {
      const ms = dv.getUint32(i, true); i += 4;
      if (b[i] === 0x4b) {  // 'K'
        const n = b[i + 1];
        keys.push({ ms, text: utf8.decode(b.subarray(i + 2, i + 2 + n)) });
        i += 2 + n;
        continue;
      }
      if (b[i] !== 0x1b || b[i + 1] !== 0x5f || b[i + 2] !== 0x47) throw new Error("bad frame at " + i);
      const len = dv.getUint32(i + 3, true);
      frames.push({ ms, p: b.subarray(i + 7, i + 7 + len) });
      i += 7 + len + 2;
    }
    return { head, frames, keys, ms: frames.length ? frames[frames.length - 1].ms : 0 };
  }

  // The host side of maya's grid protocol (render/grid_emit.hpp): a grid of
  // cells, a style table that persists across frames, and a cursor.
  class Grid {
    constructor(cols, rows) { this.styles = new Map(); this.resize(cols, rows); this.cursor = { r: 0, c: 0, on: false }; }
    resize(cols, rows) {
      this.cols = cols; this.rows = rows;
      this.ch = Array.from({ length: rows }, () => new Array(cols).fill(" "));
      this.st = Array.from({ length: rows }, () => new Array(cols).fill(0));
      this.dirty = new Set(Array.from({ length: rows }, (_, r) => r));
    }
    apply(p) {
      let i = 0;
      const u8 = () => p[i++];
      const u16 = () => { const v = p[i] | (p[i + 1] << 8); i += 2; return v; };
      const vint = () => { let v = 0, s = 0, x; do { x = p[i++]; v |= (x & 0x7f) << s; s += 7; } while (x & 0x80); return v >>> 0; };
      const color = () => {
        const k = u8();
        if (k === 0) return null;
        if (k === 1 || k === 2) return idx256(u8());
        return rgb(u8(), u8(), u8());
      };
      u8(); const type = u8(), flags = u8(); u8();
      const cols = u16(), rows = u16(), base = u16();
      if (type === 1 || type === 2 || type === 4) this.resize(cols || this.cols, rows || this.rows);
      if (flags & 1) {
        for (let n = u16(); n > 0; n--) {
          const id = u16(), fg = color(), bg = color(), at = u16();
          this.styles.set(id, { fg, bg, at });
        }
      }
      if (type === 0 || type === 1) {
        const varint = flags & 0x20;
        for (let n = u16(); n > 0; n--) {
          const r = (varint ? vint() : u16()) + base, c0 = varint ? vint() : u16();
          const len = varint ? vint() : u16(), sid = varint ? vint() : u16();
          let j = i, k = 0;
          while (k < len) { const x = p[j]; j += x < 0x80 ? 1 : x < 0xe0 ? 2 : x < 0xf0 ? 3 : 4; k++; }
          const text = utf8.decode(p.subarray(i, j));
          i = j;
          if (r >= this.rows) continue;
          const row = this.ch[r], srow = this.st[r];
          let c = c0;
          for (const g of text) {
            if (c >= this.cols) break;
            row[c] = g; srow[c] = sid;
            if (wide(g) && c + 1 < this.cols) { row[c + 1] = ""; srow[c + 1] = sid; c += 2; } else c++;
          }
          this.dirty.add(r);
        }
      }
      if (flags & 2) {
        const old = this.cursor.r;
        this.cursor = { r: u16(), c: u16(), on: !!u8() };
        this.dirty.add(old); this.dirty.add(this.cursor.r);
      }
    }
  }

  const wide = g => {
    const o = g.codePointAt(0);
    return (o >= 0x1100 && o <= 0x115f) || (o >= 0x2e80 && o <= 0xa4cf) || (o >= 0xac00 && o <= 0xd7a3) ||
      (o >= 0xf900 && o <= 0xfaff) || (o >= 0xfe30 && o <= 0xfe4f) || (o >= 0xff00 && o <= 0xff60) ||
      (o >= 0xffe0 && o <= 0xffe6) || (o >= 0x1f300 && o <= 0x1faff) || (o >= 0x20000 && o <= 0x3fffd) ||
      WIDE_SET.has(o);
  };
  const WIDE_SET = new Set([0x231a, 0x231b, 0x23e9, 0x23ea, 0x23eb, 0x23ec, 0x23f0, 0x23f3, 0x25fd, 0x25fe, 0x2614,
    0x2615, 0x26a1, 0x26aa, 0x26ab, 0x26bd, 0x26be, 0x26c4, 0x26c5, 0x26ce, 0x26d4, 0x26ea, 0x26f2, 0x26f3, 0x26f5,
    0x26fa, 0x26fd, 0x2705, 0x270a, 0x270b, 0x2728, 0x274c, 0x274e, 0x2753, 0x2754, 0x2755, 0x2757, 0x2795, 0x2796,
    0x2797, 0x27b0, 0x27bf, 0x2b1b, 0x2b1c, 0x2b50, 0x2b55]);

  // ── painting ──────────────────────────────────────────────────────────
  const LINES = { "─": "lr", "━": "lr", "│": "ud", "┃": "ud", "┌": "rd", "┐": "ld", "└": "ru", "┘": "lu", "├": "udr",
    "┤": "udl", "┬": "lrd", "┴": "lru", "┼": "lrud", "╴": "l", "╶": "r", "╵": "u", "╷": "d" };
  const ARCS = { "╭": "rd", "╮": "ld", "╰": "ru", "╯": "lu" };
  const BLOCKS = { "█": [0, 0, 8, 8], "▌": [0, 0, 4, 8], "▐": [4, 0, 8, 8], "▀": [0, 0, 8, 4], "▄": [0, 4, 8, 8],
    "▏": [0, 0, 1, 8], "▎": [0, 0, 2, 8], "▍": [0, 0, 3, 8], "▋": [0, 0, 5, 8], "▊": [0, 0, 6, 8], "▉": [0, 0, 7, 8],
    "▁": [0, 7, 8, 8], "▂": [0, 6, 8, 8], "▃": [0, 5, 8, 8], "▅": [0, 3, 8, 8], "▆": [0, 2, 8, 8], "▇": [0, 1, 8, 8],
    "▔": [0, 0, 8, 1], "▕": [7, 0, 8, 8] };

  class Painter {
    constructor(canvas, head) { this.cv = canvas; this.g = canvas.getContext("2d", { alpha: false }); this.head = head; }

    // Size to the element: the font follows the width, so a cell is whole
    // device pixels and every glyph sits on the same grid.
    fit(cols, rows) {
      const dpr = Math.max(1, window.devicePixelRatio || 1);
      const el = this.cv.parentElement, cs = getComputedStyle(el);
      const css = (el.clientWidth - parseFloat(cs.paddingLeft) - parseFloat(cs.paddingRight)) || 800;
      const cw = Math.max(4, Math.floor((css * dpr) / cols));
      this.cw = cw;
      this.px = cw / 0.6;  // JetBrains Mono: an advance is 0.6 em
      this.chh = Math.round(this.px * 1.32);
      this.cv.width = cw * cols;
      this.cv.height = this.chh * rows;
      this.cv.style.width = (cw * cols) / dpr + "px";
      this.cv.style.height = (this.chh * rows) / dpr + "px";
      const g = this.g;
      g.textBaseline = "middle";
      this.fonts = [0, 1, 2, 3].map(s =>
        `${s & 2 ? "italic " : ""}${s & 1 ? "700" : "400"} ${this.px}px ${FONT}${SYMBOLS}`);
      this.thin = Math.max(1, Math.round(cw / 9));
    }

    rows(grid, all) {
      const rows = all ? Array.from({ length: grid.rows }, (_, r) => r) : [...grid.dirty];
      for (const r of rows) if (r >= 0 && r < grid.rows) this.row(grid, r);
      grid.dirty.clear();
    }

    row(grid, r) {
      const g = this.g, cw = this.cw, ch = this.chh, y = r * ch;
      const { fg: dfg, bg: dbg } = this.head;
      const chars = grid.ch[r], sids = grid.st[r];
      g.fillStyle = dbg;
      g.fillRect(0, y, grid.cols * cw, ch);
      // backgrounds first, as runs, so a glyph's overhang isn't cut by its neighbour's fill
      for (let c = 0; c < grid.cols;) {
        const s = grid.styles.get(sids[c]);
        let bg = s && s.bg;
        if (s && s.at & 32) bg = (s.fg || dfg);
        let e = c + 1;
        while (e < grid.cols && sids[e] === sids[c]) e++;
        if (bg) { g.fillStyle = bg; g.fillRect(c * cw, y, (e - c) * cw, ch); }
        c = e;
      }
      for (let c = 0; c < grid.cols; c++) {
        const t = chars[c];
        if (!t) continue;
        const s = grid.styles.get(sids[c]) || { fg: null, bg: null, at: 0 };
        let fg = s.fg || dfg;
        if (s.at & 32) fg = s.bg || dbg;
        if (s.at & 2) fg = mix(fg, s.bg || dbg, 0.45);
        const x = c * cw;
        if (t !== " ") {
          g.fillStyle = fg;
          if (!this.shape(t, x, y, fg)) {
            g.font = this.fonts[(s.at & 1) | ((s.at & 4) >> 1)];
            const w = wide(t) ? 2 * cw : cw;
            const m = g.measureText(t).width;
            if (m > w * 1.05) {  // a fallback glyph wider than its cells: squeeze, never spill
              g.save(); g.translate(x + w / 2, y + ch / 2); g.scale(w / m, 1); g.textAlign = "center";
              g.fillText(t, 0, 0); g.restore();
            } else {
              g.textAlign = "left";
              g.fillText(t, x + (w - m) / 2, y + ch / 2 + this.px * 0.02);
            }
          }
        }
        if (s.at & 8) { g.fillStyle = fg; g.fillRect(x, y + ch - this.thin * 2, cw, this.thin); }
        if (s.at & 16) { g.fillStyle = fg; g.fillRect(x, y + ch / 2, cw, this.thin); }
      }
      const cur = grid.cursor;
      if (cur.on && cur.r === r && this.blink) {
        g.fillStyle = CURSOR;
        g.fillRect(cur.c * cw, y + ch * 0.12, Math.max(2, Math.round(cw / 5)), ch * 0.76);
      }
    }

    // box drawing and blocks: geometry, so lines run cell to cell unbroken
    shape(t, x, y, color) {
      const g = this.g, w = this.cw, h = this.chh, th = this.thin;
      const cx = x + Math.floor(w / 2), cy = y + Math.floor(h / 2), o = Math.floor(th / 2);
      const seg = s => {
        if (s.includes("l")) g.fillRect(x, cy - o, cx - x + th - o, th);
        if (s.includes("r")) g.fillRect(cx - o, cy - o, x + w - cx + o, th);
        if (s.includes("u")) g.fillRect(cx - o, y, th, cy - y + th - o);
        if (s.includes("d")) g.fillRect(cx - o, cy - o, th, y + h - cy + o);
      };
      if (LINES[t]) { seg(LINES[t]); return true; }
      if (ARCS[t]) {
        const s = ARCS[t], r = Math.min(w, h) / 2;
        const ex = s.includes("r") ? x + w : x, ey = s.includes("d") ? y + h : y;
        g.save(); g.strokeStyle = color; g.lineWidth = th; g.beginPath();
        g.moveTo(cx, ey);
        g.arcTo(cx, cy, ex, cy, r);
        g.lineTo(ex, cy);
        g.stroke(); g.restore();
        return true;
      }
      const b = BLOCKS[t];
      if (b) { g.fillRect(x + (w * b[0]) / 8, y + (h * b[1]) / 8, (w * (b[2] - b[0])) / 8, (h * (b[3] - b[1])) / 8); return true; }
      return false;
    }
  }

  // ── the player ────────────────────────────────────────────────────────
  class Player {
    constructor(fig, cast) {
      this.fig = fig; this.cast = cast;
      this.screen = fig.querySelector(".screen");
      this.cv = document.createElement("canvas");
      this.cv.setAttribute("role", "img");
      this.cv.setAttribute("aria-label", fig.dataset.alt || "a recording of zero");
      this.screen.replaceChildren(this.cv);
      this.keycap = document.createElement("kbd"); this.keycap.className = "keycap";
      this.screen.append(this.keycap);
      this.bar = fig.querySelector(".progress");
      this.fill = fig.querySelector(".progress i");
      this.btn = fig.querySelector(".play");
      this.paint = new Painter(this.cv, cast.head);
      this.t = 0; this.fi = 0; this.playing = false; this.paint.blink = true;  // (a steady beam)
      this.reset();
      this.layout();
      this.seek(0);
      this.wire();
    }
    reset() { this.grid = new Grid(this.cast.head.cols, this.cast.head.rows); this.fi = 0; }
    layout() { this.paint.fit(this.grid.cols, this.grid.rows); this.paint.rows(this.grid, true); }
    // bring the grid to time t (forward is incremental; back replays from the start)
    seek(t) {
      if (t < this.t || this.fi === 0 && t === 0) this.reset();
      const fr = this.cast.frames;
      while (this.fi < fr.length && fr[this.fi].ms <= t) {
        const g = this.grid, cols = g.cols, rows = g.rows;
        g.apply(fr[this.fi++].p);
        if (g.cols !== cols || g.rows !== rows) this.layout();
      }
      this.t = t;
      this.paint.rows(this.grid, false);
      this.fill.style.width = (100 * t / (this.cast.ms + 1500)) + "%";
      const k = [...this.cast.keys].reverse().find(k => k.ms <= t && t < k.ms + KEY_MS);
      if (k) { this.keycap.textContent = k.text; this.keycap.classList.add("on"); } else this.keycap.classList.remove("on");
    }
    redraw() { this.reset(); const t = this.t; this.t = 0; this.layout(); this.seek(t); }
    play() {
      if (this.playing) return;
      this.playing = true; this.fig.classList.add("playing");
      let last = performance.now();
      const tick = now => {
        if (!this.playing) return;
        let t = this.t + (now - last); last = now;
        if (t > this.cast.ms + 1500) { this.t = 0; this.reset(); this.layout(); t = 0; }  // hold the end, then loop
        this.seek(t);
        this.raf = requestAnimationFrame(tick);
      };
      this.raf = requestAnimationFrame(tick);
    }
    pause() { this.playing = false; this.fig.classList.remove("playing"); cancelAnimationFrame(this.raf); }
    wire() {
      this.btn?.addEventListener("click", () => (this.playing ? this.pause() : this.play()));
      this.screen.addEventListener("click", () => (this.playing ? this.pause() : this.play()));
      const scrub = e => {
        const r = this.bar.getBoundingClientRect();
        const f = Math.min(1, Math.max(0, (e.clientX - r.left) / r.width));
        this.seek(f * (this.cast.ms + 1500));
      };
      this.bar.addEventListener("pointerdown", e => {
        this.pause(); this.bar.setPointerCapture(e.pointerId); scrub(e);
        const move = ev => scrub(ev);
        const up = () => { this.bar.removeEventListener("pointermove", move); this.bar.removeEventListener("pointerup", up); this.play(); };
        this.bar.addEventListener("pointermove", move); this.bar.addEventListener("pointerup", up);
      });
      let w = this.screen.clientWidth;
      new ResizeObserver(() => { if (this.screen.clientWidth !== w) { w = this.screen.clientWidth; this.redraw(); } }).observe(this.screen);
      matchMedia(`(resolution: ${devicePixelRatio}dppx)`).addEventListener?.("change", () => this.redraw());
    }
  }

  const still = matchMedia("(prefers-reduced-motion: reduce)").matches;
  const seen = new IntersectionObserver(es => {
    for (const e of es) {
      const p = e.target._player;
      if (!p) continue;
      if (e.isIntersecting && !still) p.play(); else p.pause();
    }
  }, { threshold: 0.35 });

  async function boot(fig) {
    try {
      const cast = await fetchCast(fig.dataset.src);
      await document.fonts.load(`400 16px "JetBrains Mono"`).catch(() => {});
      await document.fonts.load(`700 16px "JetBrains Mono"`).catch(() => {});
      const p = new Player(fig, cast);
      fig._player = p;
      fig.classList.add("ready");
      if (still) p.seek(cast.ms);
      seen.observe(fig);
    } catch (err) {
      fig.classList.add("failed");
      console.warn("cast:", err);
    }
  }
  for (const fig of document.querySelectorAll("figure.cast[data-src]")) boot(fig);
})();
