// zero's demo player. Each demo is a recording of the real zero as maya's
// GRID PROTOCOL -- the binary cell frames maya sends a host that paints cells
// itself (tools/zero_cast.cpp writes them) -- and this is such a host: it
// keeps the cell grid and lays every row out as real text on an exact grid.
// The grid is pure CSS (a cell is the box's width / cols, a row twice that),
// so it fills the box at any width or zoom, stays sharp, and can be selected.
// Box drawing and blocks are drawn as geometry, so borders meet.
//
//   <figure class="demo" data-casts='[{"name","src","caption"}, ...]'>
//
// One box, a picker of demos; each plays when in view and moves on to the
// next when it ends. Click to pause; the line under it scrubs.
(() => {
  "use strict";
  const KEY_MS = 1300, HOLD_MS = 1800, MIN_ROWS = 8;
  const XTERM16 = ["#45475a", "#f38ba8", "#a6e3a1", "#f9e2af", "#89b4fa", "#f5c2e7", "#94e2d5", "#bac2de",
                   "#585b70", "#f38ba8", "#a6e3a1", "#f9e2af", "#89b4fa", "#f5c2e7", "#94e2d5", "#a6adc8"];
  const rgb = (r, g, b) => "#" + ((1 << 24) | (r << 16) | (g << 8) | b).toString(16).slice(1);
  const idx256 = i => {
    if (i < 16) return XTERM16[i];
    if (i < 232) { i -= 16; const v = [0, 95, 135, 175, 215, 255]; return rgb(v[(i / 36) | 0], v[((i / 6) | 0) % 6], v[i % 6]); }
    const g = 8 + (i - 232) * 10; return rgb(g, g, g);
  };
  const mix = (a, b, t) => {
    const p = s => [1, 3, 5].map(i => parseInt(s.slice(i, i + 2), 16));
    const x = p(a), y = p(b);
    return rgb(...x.map((v, i) => Math.round(v * (1 - t) + y[i] * t)));
  };
  const esc = s => s.replace(/[&<>]/g, c => (c === "&" ? "&amp;" : c === "<" ? "&lt;" : "&gt;"));

  // ── the file: a JSON head line, then u32 ms · (ESC _ G u32 len payload ESC \ | 'K' u8 len utf8)
  const utf8 = new TextDecoder();
  async function fetchCast(url) {
    const res = await fetch(url);
    if (!res.ok) throw new Error(url + ": " + res.status);
    let buf = new Uint8Array(await res.arrayBuffer());
    if (buf[0] === 0x1f && buf[1] === 0x8b) {  // gzip (unless the server undid it)
      const s = new Blob([buf]).stream().pipeThrough(new DecompressionStream("gzip"));
      buf = new Uint8Array(await new Response(s).arrayBuffer());
    }
    const nl = buf.indexOf(10);
    const head = JSON.parse(utf8.decode(buf.subarray(0, nl)));
    const dv = new DataView(buf.buffer, buf.byteOffset, buf.byteLength);
    const frames = [], keys = [];
    for (let i = nl + 1; i + 4 <= buf.length;) {
      const ms = dv.getUint32(i, true); i += 4;
      if (buf[i] === 0x4b) {
        const n = buf[i + 1];
        keys.push({ ms, text: utf8.decode(buf.subarray(i + 2, i + 2 + n)) });
        i += 2 + n;
        continue;
      }
      if (buf[i] !== 0x1b || buf[i + 1] !== 0x5f || buf[i + 2] !== 0x47) throw new Error("bad frame at " + i);
      const len = dv.getUint32(i + 3, true);
      frames.push({ ms, p: buf.subarray(i + 7, i + 7 + len) });
      i += 7 + len + 2;
    }
    const cast = { head, frames, keys, ms: frames.length ? frames[frames.length - 1].ms : 0 };
    // zero lives under your prompt: show only the rows it ever reaches
    const g = new Grid(head.cols, head.rows);
    let used = 0;
    for (const f of frames) {
      g.apply(f.p);
      for (let r = g.rows - 1; r >= used; r--)
        if ((g.cur.on && g.cur.r === r) || g.ch[r].some((c, k) => (c && c !== " ") || bgOf(g, g.st[r][k]))) { used = r + 1; break; }
    }
    cast.shown = Math.min(head.rows, Math.max(MIN_ROWS, used));
    return cast;
  }
  const bgOf = (g, sid) => { const s = g.styles.get(sid); return s && (s.bg || s.at & 32); };

  // The host side of the grid protocol (maya render/grid_emit.hpp).
  class Grid {
    constructor(cols, rows) { this.styles = new Map(); this.cur = { r: 0, c: 0, on: false }; this.resize(cols, rows); }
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
      const color = () => { const k = u8(); return k === 0 ? null : k < 3 ? idx256(u8()) : rgb(u8(), u8(), u8()); };
      u8(); const type = u8(), flags = u8(); u8();
      const cols = u16(), rows = u16(), base = u16();
      if (type === 1 || type === 2 || type === 4) this.resize(cols || this.cols, rows || this.rows);
      if (flags & 1) for (let n = u16(); n > 0; n--) { const id = u16(); this.styles.set(id, { fg: color(), bg: color(), at: u16() }); }
      if (type === 0 || type === 1) {
        const v = flags & 0x20;
        for (let n = u16(); n > 0; n--) {
          const r = (v ? vint() : u16()) + base, c0 = v ? vint() : u16(), len = v ? vint() : u16(), sid = v ? vint() : u16();
          let j = i;
          for (let k = 0; k < len; k++) { const x = p[j]; j += x < 0x80 ? 1 : x < 0xe0 ? 2 : x < 0xf0 ? 3 : 4; }
          const text = utf8.decode(p.subarray(i, j));
          i = j;
          if (r >= this.rows) continue;
          const row = this.ch[r], srow = this.st[r];
          let c = c0;
          for (const ch of text) {
            if (c >= this.cols) break;
            row[c] = ch; srow[c] = sid;
            if (wide(ch) && c + 1 < this.cols) { row[c + 1] = ""; srow[c + 1] = sid; c += 2; } else c++;
          }
          this.dirty.add(r);
        }
      }
      if (flags & 2) { this.dirty.add(this.cur.r); this.cur = { r: u16(), c: u16(), on: !!u8() }; this.dirty.add(this.cur.r); }
    }
  }
  const WIDE = new Set([0x231a, 0x231b, 0x23e9, 0x23ea, 0x23eb, 0x23ec, 0x23f0, 0x23f3, 0x25fd, 0x25fe, 0x2614, 0x2615,
    0x26a1, 0x26aa, 0x26ab, 0x26bd, 0x26be, 0x26c4, 0x26c5, 0x26ce, 0x26d4, 0x26ea, 0x26f2, 0x26f3, 0x26f5, 0x26fa, 0x26fd,
    0x2705, 0x270a, 0x270b, 0x2728, 0x274c, 0x274e, 0x2753, 0x2754, 0x2755, 0x2757, 0x2795, 0x2796, 0x2797, 0x27b0, 0x27bf,
    0x2b1b, 0x2b1c, 0x2b50, 0x2b55]);
  const wide = ch => {
    const o = ch.codePointAt(0);
    return (o >= 0x1100 && o <= 0x115f) || (o >= 0x2e80 && o <= 0xa4cf) || (o >= 0xac00 && o <= 0xd7a3) ||
      (o >= 0xf900 && o <= 0xfaff) || (o >= 0xfe30 && o <= 0xfe4f) || (o >= 0xff00 && o <= 0xff60) ||
      (o >= 0xffe0 && o <= 0xffe6) || (o >= 0x1f300 && o <= 0x1faff) || (o >= 0x20000 && o <= 0x3fffd) || WIDE.has(o);
  };

  // ── box drawing and blocks: two pseudo-elements a cell, so lines run unbroken
  const LINES = { "─": "lr", "━": "lr", "│": "ud", "┃": "ud", "┌": "rd", "┐": "ld", "└": "ru", "┘": "lu", "├": "udr", "┤": "udl",
    "┬": "lrd", "┴": "lru", "┼": "lrud", "╴": "l", "╶": "r", "╵": "u", "╷": "d" };
  // a rounded corner: a box from the cell's centre to the two edges it joins,
  // its two inner sides bordered and their shared corner rounded
  const ARCS = { "╭": ["right", "bottom"], "╮": ["left", "bottom"], "╰": ["right", "top"], "╯": ["left", "top"] };
  const BLOCKS = { "█": [0, 0, 8, 8], "▌": [0, 0, 4, 8], "▐": [4, 0, 8, 8], "▀": [0, 0, 8, 4], "▄": [0, 4, 8, 8], "▏": [0, 0, 1, 8],
    "▎": [0, 0, 2, 8], "▍": [0, 0, 3, 8], "▋": [0, 0, 5, 8], "▊": [0, 0, 6, 8], "▉": [0, 0, 7, 8], "▁": [0, 7, 8, 8], "▂": [0, 6, 8, 8],
    "▃": [0, 5, 8, 8], "▅": [0, 3, 8, 8], "▆": [0, 2, 8, 8], "▇": [0, 1, 8, 8], "▔": [0, 0, 8, 1], "▕": [7, 0, 8, 8] };
  const shapeCss = (() => {
    const g = ch => ".dg .g" + ch.codePointAt(0).toString(16);
    const H = "top:calc(50% - var(--t) / 2);height:var(--t)", V = "left:calc(50% - var(--t) / 2);width:var(--t)";
    let css = "";
    for (const [ch, s] of Object.entries(LINES)) {
      const h = s.includes("l") && s.includes("r") ? "left:0;right:0" : s.includes("l") ? "left:0;right:calc(50% - var(--t) / 2)" : s.includes("r") ? "left:calc(50% - var(--t) / 2);right:0" : "";
      const v = s.includes("u") && s.includes("d") ? "top:0;bottom:0" : s.includes("u") ? "top:0;bottom:calc(50% - var(--t) / 2)" : s.includes("d") ? "top:calc(50% - var(--t) / 2);bottom:0" : "";
      if (h) css += `${g(ch)}::before{content:"";${H};${h}}`;
      if (v) css += `${g(ch)}::after{content:"";${V};${v}}`;
    }
    for (const [ch, [x, y]] of Object.entries(ARCS)) {  // x, y: the edges it runs to
      const ix = x === "left" ? "right" : "left", iy = y === "top" ? "bottom" : "top";
      css += `${g(ch)}::before{content:"";background:none!important;${ix}:calc(50% - var(--t) / 2);${iy}:calc(50% - var(--t) / 2);${x}:0;${y}:0;` +
        `border-${ix}:var(--t) solid;border-${iy}:var(--t) solid;border-${iy}-${ix}-radius:calc(var(--cw) * .9)}`;
    }
    for (const [ch, b] of Object.entries(BLOCKS))
      css += `${g(ch)}::before{content:"";left:${b[0] * 12.5}%;right:${100 - b[2] * 12.5}%;top:${b[1] * 12.5}%;bottom:${100 - b[3] * 12.5}%}`;
    return css;
  })();
  const shaped = ch => ch in LINES || ch in ARCS || ch in BLOCKS;

  // One row as HTML: backgrounds as runs, ASCII text as runs (the font's own
  // advance is the cell), anything else a cell of its own, centred.
  function rowHtml(g, r, head, cursorOn) {
    const ch = g.ch[r], st = g.st[r], cols = g.cols;
    const look = sid => {
      const s = g.styles.get(sid) || { fg: null, bg: null, at: 0 };
      let fg = s.fg || head.fg, bg = s.bg;
      if (s.at & 32) { fg = s.bg || head.bg; bg = s.fg || head.fg; }
      if (s.at & 2) fg = mix(fg, bg || head.bg, 0.45);
      return { fg, bg, at: s.at };
    };
    let h = "";
    for (let c = 0; c < cols;) {  // backgrounds
      const bg = look(st[c]).bg;
      let e = c + 1;
      while (e < cols && look(st[e]).bg === bg) e++;
      if (bg) h += `<b style="--c:${c};--n:${e - c};background:${bg}"></b>`;
      c = e;
    }
    const fmt = (s) => {
      let a = `color:${s.fg}`;
      if (s.at & 1) a += ";font-weight:700";
      if (s.at & 4) a += ";font-style:italic";
      if (s.at & 24) a += `;text-decoration:${s.at & 8 ? "underline" : ""}${s.at & 16 ? " line-through" : ""}`;
      return a;
    };
    for (let c = 0; c < cols;) {
      const t = ch[c];
      if (!t || t === " ") { c++; continue; }
      const s = look(st[c]);
      const cp = t.codePointAt(0);
      if (cp < 0x7f) {
        let e = c + 1, txt = t;
        while (e < cols && st[e] === st[c] && ch[e] && ch[e].codePointAt(0) < 0x7f) txt += ch[e++];
        h += `<span style="--c:${c};${fmt(s)}">${esc(txt.replace(/ +$/, ""))}</span>`;
        c = e;
      } else if (shaped(t)) {
        h += `<i class="g${cp.toString(16)}" style="--c:${c};color:${s.fg}"></i>`;
        c++;
      } else {
        const w = wide(t) ? 2 : 1;
        h += `<u style="--c:${c};--n:${w};${fmt(s)}">${esc(t)}</u>`;
        c += w;
      }
    }
    if (cursorOn) h += `<s style="--c:${g.cur.c}"></s>`;
    return h;
  }

  // ── a box that plays casts ──────────────────────────────────────────────
  class Demo {
    constructor(fig, list) {
      this.fig = fig; this.list = list; this.idx = 0; this.casts = new Map();
      this.screen = fig.querySelector(".replay-screen");
      this.gridEl = document.createElement("div");
      this.gridEl.className = "dg";
      this.gridEl.setAttribute("role", "img");
      this.screen.replaceChildren(this.gridEl);
      this.keycap = fig.querySelector(".keycap");
      this.fill = fig.querySelector(".scrub i");
      this.caption = fig.querySelector(".demo-caption");
      this.picks = [...fig.querySelectorAll(".demo-pick button")];
      this.playing = false; this.inView = false; this.paused = false;
      this.picks.forEach((b, i) => b.addEventListener("click", () => { this.paused = false; this.load(i); }));
      this.screen.addEventListener("click", () => { this.paused = !this.paused; this.paused ? this.stop() : this.play(); });
      const bar = fig.querySelector(".scrub");
      const scrub = e => {
        if (!this.cast) return;
        const r = bar.getBoundingClientRect();
        this.seek(Math.min(1, Math.max(0, (e.clientX - r.left) / r.width)) * this.cast.ms);
      };
      bar.addEventListener("pointerdown", e => {
        this.stop(); bar.setPointerCapture(e.pointerId); scrub(e);
        bar.onpointermove = scrub;
        bar.onpointerup = () => { bar.onpointermove = bar.onpointerup = null; if (!this.paused) this.play(); };
      });
    }
    async get(i) {
      const d = this.list[i];
      if (!this.casts.has(d.name)) this.casts.set(d.name, fetchCast(d.src));
      return this.casts.get(d.name);
    }
    async load(i) {
      this.stop();
      this.idx = i;
      this.picks.forEach((b, k) => b.toggleAttribute("aria-current", k === i));
      const d = this.list[i];
      this.caption.textContent = d.caption;
      this.gridEl.setAttribute("aria-label", d.caption);
      this.cast = await this.get(i);
      if (this.idx !== i) return;
      const h = this.cast.head;
      this.gridEl.style.cssText = `--cols:${h.cols};--rows:${this.cast.shown};background:${h.bg};color:${h.fg}`;
      this.fig.style.setProperty("--demo-bg", h.bg);
      this.restart();
      if (still) this.seek(this.cast.ms); else if (this.inView && !this.paused) this.play();
      this.get((i + 1) % this.list.length).catch(() => {});  // the next one, ready
    }
    restart() {
      const h = this.cast.head;
      this.grid = new Grid(h.cols, h.rows); this.fi = 0; this.t = 0;
      this.gridEl.replaceChildren(...Array.from({ length: this.cast.shown }, () => document.createElement("div")));
    }
    seek(t) {
      if (t < this.t) this.restart();
      const fr = this.cast.frames;
      while (this.fi < fr.length && fr[this.fi].ms <= t) this.grid.apply(fr[this.fi++].p);
      this.t = t;
      const g = this.grid, rows = this.gridEl.children;
      for (const r of g.dirty) if (r < rows.length) rows[r].innerHTML = rowHtml(g, r, this.cast.head, g.cur.on && g.cur.r === r);
      g.dirty.clear();
      this.fill.style.width = (100 * Math.min(1, t / this.cast.ms)) + "%";
      let k = null;
      for (const x of this.cast.keys) if (x.ms <= t && t < x.ms + KEY_MS) k = x;
      if (k) { this.keycap.textContent = k.text; this.keycap.classList.add("on"); } else this.keycap.classList.remove("on");
    }
    play() {
      if (this.playing || !this.cast) return;
      this.playing = true; this.fig.classList.remove("paused");
      let last = performance.now();
      const tick = now => {
        if (!this.playing) return;
        const t = this.t + Math.min(100, now - last); last = now;
        if (t > this.cast.ms + HOLD_MS) { this.playing = false; this.load((this.idx + 1) % this.list.length); return; }
        this.seek(Math.min(t, this.cast.ms + HOLD_MS));
        this.raf = requestAnimationFrame(tick);
      };
      this.raf = requestAnimationFrame(tick);
    }
    stop() { this.playing = false; cancelAnimationFrame(this.raf); if (this.paused) this.fig.classList.add("paused"); }
  }

  const still = matchMedia("(prefers-reduced-motion: reduce)").matches;
  const style = document.createElement("style");
  style.textContent = shapeCss;
  document.head.append(style);
  const seen = new IntersectionObserver(es => {
    for (const e of es) {
      const d = e.target._demo;
      d.inView = e.isIntersecting;
      if (d.inView && !d.paused && !still) d.play(); else d.stop();
    }
  }, { threshold: 0.3 });
  for (const fig of document.querySelectorAll("figure.demo[data-casts]")) {
    const d = new Demo(fig, JSON.parse(fig.dataset.casts));
    fig._demo = d;
    document.fonts.load('400 13px "JetBrains Mono"').finally(() => d.load(0).then(() => seen.observe(fig))
      .catch(err => { fig.classList.add("failed"); console.warn("demo:", err); }));
  }
})();
