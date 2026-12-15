// zero's site: copy buttons, search (/), the sidebar on small screens, the
// table of contents following the scroll. No framework, no build step.
(() => {
  const $ = (s, r = document) => r.querySelector(s);
  const $$ = (s, r = document) => [...r.querySelectorAll(s)];
  // Umami (self-hosted, no cookies). Absent when blocked: every call is a no-op.
  const track = (name, data) => { try { window.umami?.track(name, data); } catch {} };

  // copy buttons: an install line (data-copy) or the code block they sit in
  for (const b of $$(".copy")) {
    b.addEventListener("click", async () => {
      const src = b.dataset.copy ? $(b.dataset.copy) : b.parentElement.querySelector("pre");
      const text = (src ? src.innerText : "").replace(/^\$ /gm, "");
      try { await navigator.clipboard.writeText(text.trim()); } catch { return; }
      const id = b.dataset.copy;
      track(id === "#install-line" ? "copy-install" : id === "#install-line-win" ? "copy-install-windows" : "copy-code",
            { page: location.pathname });
      b.textContent = "copied"; b.classList.add("done");
      setTimeout(() => { b.textContent = "copy"; b.classList.remove("done"); }, 1400);
    });
  }

  // the pages list, on a phone
  const side = $(".sidebar");
  $(".menu-toggle")?.addEventListener("click", () => side.classList.toggle("open"));

  // on this page: the heading you're reading is lit
  const toc = $$(".toc a");
  if (toc.length) {
    const heads = toc.map(a => document.getElementById(decodeURIComponent(a.hash.slice(1)))).filter(Boolean);
    const lit = () => {
      let cur = heads[0];
      for (const h of heads) if (h.getBoundingClientRect().top < 120) cur = h;
      for (const a of toc) a.classList.toggle("on", a.hash.slice(1) === cur?.id);
    };
    addEventListener("scroll", lit, { passive: true });
    lit();
  }

  // search: every page and heading, matched as you type
  const dlg = $(".search"), input = $(".search input"), out = $(".results");
  let index = null, hits = [], at = 0;
  const load = async () => index ??= await (await fetch(window.ZERO_BASE + "assets/search.json")).json();
  const esc = s => s.replace(/[&<>]/g, c => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;" }[c]));
  const mark = (s, words) => {
    let h = esc(s);
    for (const w of words) h = h.replace(new RegExp("(" + w.replace(/[.*+?^${}()|[\]\\]/g, "\\$&") + ")", "ig"), "<mark>$1</mark>");
    return h;
  };
  const open = async () => { dlg.hidden = false; input.value = ""; input.focus(); await load(); show(); };
  const close = () => { dlg.hidden = true; };
  const show = () => {
    const words = input.value.toLowerCase().split(/\s+/).filter(Boolean);
    hits = [];
    if (!words.length) {
      hits = index.map(p => ({ u: p.u, t: p.t, sub: p.d, score: 0 }));
    } else {
      for (const p of index) {
        const title = p.t.toLowerCase(), body = p.x.toLowerCase();
        if (!words.every(w => title.includes(w) || body.includes(w) || p.h.some(h => h[1].toLowerCase().includes(w)))) continue;
        let score = words.reduce((s, w) => s + (title.includes(w) ? 10 : 0) + (p.d.toLowerCase().includes(w) ? 3 : 0), 0);
        hits.push({ u: p.u, t: p.t, sub: p.d, score });
        for (const [id, h] of p.h) {
          const hl = h.toLowerCase();
          if (words.every(w => hl.includes(w))) hits.push({ u: p.u + "#" + id, t: h, sub: p.t, score: score + 6 });
        }
        if (!words.every(w => title.includes(w))) {  // a line of the text around the first match
          const i = body.indexOf(words[0]);
          if (i >= 0) hits[hits.length - 1 - 0].sub = (i > 40 ? "…" : "") + p.x.slice(Math.max(0, i - 40), i + 90) + "…";
        }
      }
      hits.sort((a, b) => b.score - a.score);
    }
    hits = hits.slice(0, 30);
    at = 0;
    out.innerHTML = hits.length
      ? hits.map((h, k) => `<a href="${h.u}" class="${k === 0 ? "on" : ""}"><b>${mark(h.t, words)}</b><span>${mark(h.sub || "", words)}</span></a>`).join("")
      : `<div class="none">Nothing for “${esc(input.value)}”.</div>`;
  };
  const move = d => {
    const as = $$("a", out);
    if (!as.length) return;
    as[at]?.classList.remove("on");
    at = (at + d + as.length) % as.length;
    as[at].classList.add("on");
    as[at].scrollIntoView({ block: "nearest" });
  };
  $(".search-open")?.addEventListener("click", () => { track("search-open", { page: location.pathname }); open(); });

  // where people go next: GitHub, releases, installers
  document.addEventListener("click", e => {
    const a = e.target.closest?.("a[href]");
    if (!a || a.host === location.host) return;
    const u = new URL(a.href, location.href);
    const kind = u.pathname.includes("/releases") ? "releases-click"
               : u.host === "github.com" ? "github-click" : "outbound-click";
    track(kind, { to: u.host + u.pathname, page: location.pathname });
  });
  input?.addEventListener("input", show);
  dlg?.addEventListener("click", e => { if (e.target === dlg) close(); });
  addEventListener("keydown", e => {
    if (!dlg) return;
    if (dlg.hidden) {
      if ((e.key === "/" || (e.key === "k" && (e.metaKey || e.ctrlKey))) && !/input|textarea/i.test(document.activeElement.tagName)) {
        e.preventDefault(); open();
      }
      return;
    }
    if (e.key === "Escape") close();
    else if (e.key === "ArrowDown") { e.preventDefault(); move(1); }
    else if (e.key === "ArrowUp") { e.preventDefault(); move(-1); }
    else if (e.key === "Enter") { const a = $$("a", out)[at]; if (a) location.href = a.href; }
  });
})();
