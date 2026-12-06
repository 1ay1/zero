#!/usr/bin/env python3
"""Build zero's website: the manual (docs/*.md) and a home page, as static
HTML in one folder. No dependencies but Python 3.

    python3 tools/site.py                    # -> _site/
    python3 tools/site.py --out DIR --base /zero/
    python3 tools/site.py --shots build/release/tests/zero_shot build/release/zero
                                             # retake site/shots/*.html from the real zero first

The pages are written in a plain Markdown subset (see docs/contributing.md);
this file turns that into HTML. Screenshots are zero itself, rendered by
tools/zero_shot.cpp, kept in site/shots/ so the site builds without zero.
"""
import argparse, gzip, html, json, os, re, shutil, subprocess, sys
from datetime import date

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
DOCS = os.path.join(ROOT, "docs")
SITE = os.path.join(ROOT, "site")
REPO = "https://github.com/1ay1/zero"
SECTIONS = ["Start", "Guide", "Concepts", "Project"]

# ── markdown ─────────────────────────────────────────────────────────────────

def slugify(text):
    t = re.sub(r"<[^>]+>", "", text)              # tags out
    t = re.sub(r"[`*_]", "", t).strip().lower()
    t = re.sub(r"[^\w\- ]", "", t, flags=re.UNICODE)
    return t.replace(" ", "-")

ALLOWED_TAGS = re.compile(r"&lt;(/?)(kbd|small|br|sup|sub)\s*/?&gt;")

def inline(text, link):
    """Inline markdown -> HTML. `link` maps a markdown href to a site href."""
    codes = []
    def keep(m):
        codes.append("<code>" + html.escape(m.group(2)) + "</code>")
        return f"\x00{len(codes)-1}\x00"
    text = re.sub(r"(`+)(.+?)\1", keep, text)
    text = html.escape(text, quote=False)
    text = ALLOWED_TAGS.sub(lambda m: f"<{m.group(1)}{m.group(2)}>", text)
    text = re.sub(r"&lt;(https?://[^&\s]+)&gt;", lambda m: f'<a href="{m.group(1)}">{m.group(1)}</a>', text)
    text = re.sub(r"!\[([^\]]*)\]\(([^)\s]+)\)", lambda m: f'<img src="{link(m.group(2))}" alt="{m.group(1)}" loading="lazy">', text)
    text = re.sub(r"\[([^\]]+)\]\(([^)\s]+)\)", lambda m: f'<a href="{link(m.group(2))}">{m.group(1)}</a>', text)
    text = re.sub(r"\*\*(.+?)\*\*", r"<strong>\1</strong>", text)
    text = re.sub(r"(?<![\w*])\*(?!\s)(.+?)(?<!\s)\*(?![\w*])", r"<em>\1</em>", text)
    text = re.sub(r"(?<!\w)_(?!\s)(.+?)(?<!\s)_(?!\w)", r"<em>\1</em>", text)
    text = text.replace("\\|", "|")
    return re.sub(r"\x00(\d+)\x00", lambda m: codes[int(m.group(1))], text)

def highlight(code, lang):
    out = []
    for line in code.split("\n"):
        e = html.escape(line)
        if lang in ("sh", "bash", "shell", "console"):
            if line.lstrip().startswith("#"):
                e = f'<span class="c">{e}</span>'
            else:
                e = re.sub(r"^(\$ )", r'<span class="p">\1</span>', e)
                e = re.sub(r"(\s)(#.*)$", r'\1<span class="c">\2</span>', e)
        elif lang in ("vibe", "conf", "ini"):
            if line.lstrip().startswith("#"):
                e = f'<span class="c">{e}</span>'
            else:
                e = re.sub(r"^(\s*)([\w.-]+)(\s*\{)", r'\1<span class="k">\2</span>\3', e)
                e = re.sub(r"^(\s+)([\w.-]+)(\s+)(\S.*)$", r'\1<span class="k">\2</span>\3<span class="s">\4</span>', e)
        out.append(e)
    return "\n".join(out)

def split_row(line):
    cells, cur, i = [], "", 0
    s = line.strip()
    if s.startswith("|"): s = s[1:]
    if s.endswith("|") and not s.endswith("\\|"): s = s[:-1]
    while i < len(s):
        if s[i] == "\\" and i + 1 < len(s) and s[i + 1] == "|":
            cur += "\\|"; i += 2; continue
        if s[i] == "|":
            cells.append(cur.strip()); cur = ""; i += 1; continue
        cur += s[i]; i += 1
    cells.append(cur.strip())
    return cells

LIST_RE = re.compile(r"^(\s*)([-*]|\d+\.)\s+(.*)$")

def render(md, link):
    """Markdown -> (html, headings[(level, id, text)])."""
    lines = md.split("\n")
    out, heads, i = [], [], 0
    def para(buf):
        if buf: out.append("<p>" + inline(" ".join(l.strip() for l in buf), link) + "</p>")
    buf = []
    while i < len(lines):
        line = lines[i]
        if line.startswith("```"):
            para(buf); buf = []
            lang = line[3:].strip()
            j = i + 1
            code = []
            while j < len(lines) and not lines[j].startswith("```"):
                code.append(lines[j]); j += 1
            cls = f' class="lang-{lang}"' if lang else ""
            copy = '<button class="copy" aria-label="Copy">copy</button>' if lang in ("sh", "bash", "shell") else ""
            out.append(f'<div class="code">{copy}<pre{cls}><code>{highlight(chr(10).join(code), lang)}</code></pre></div>')
            i = j + 1; continue
        m = re.match(r"^(#{1,6})\s+(.*?)\s*#*$", line)
        if m:
            para(buf); buf = []
            lvl, text = len(m.group(1)), m.group(2)
            hid = slugify(text)
            base, n = hid, 1
            while any(h[1] == hid for h in heads):
                hid = f"{base}-{n}"; n += 1
            heads.append((lvl, hid, re.sub(r"<[^>]+>", "", inline(text, link))))
            anchor = f'<a class="anchor" href="#{hid}" aria-hidden="true">#</a>' if lvl > 1 else ""
            out.append(f'<h{lvl} id="{hid}">{inline(text, link)}{anchor}</h{lvl}>')
            i += 1; continue
        if re.match(r"^\s*(---|\*\*\*)\s*$", line):
            para(buf); buf = []
            out.append("<hr>"); i += 1; continue
        if line.lstrip().startswith("|") and i + 1 < len(lines) and re.match(r"^\s*\|?\s*:?-+", lines[i + 1]):
            para(buf); buf = []
            head = split_row(line)
            aligns = []
            for c in split_row(lines[i + 1]):
                aligns.append("right" if c.endswith(":") and not c.startswith(":") else "center" if c.startswith(":") and c.endswith(":") else "")
            rows = []
            j = i + 2
            while j < len(lines) and lines[j].lstrip().startswith("|"):
                rows.append(split_row(lines[j])); j += 1
            def td(tag, c, k):
                a = aligns[k] if k < len(aligns) and aligns[k] else ""
                st = f' style="text-align:{a}"' if a else ""
                return f"<{tag}{st}>{inline(c, link)}</{tag}>"
            t = '<div class="table"><table><thead><tr>' + "".join(td("th", c, k) for k, c in enumerate(head)) + "</tr></thead><tbody>"
            for r in rows:
                t += "<tr>" + "".join(td("td", c, k) for k, c in enumerate(r)) + "</tr>"
            out.append(t + "</tbody></table></div>")
            i = j; continue
        if line.startswith(">"):
            para(buf); buf = []
            q = []
            while i < len(lines) and lines[i].startswith(">"):
                q.append(lines[i][1:].lstrip()); i += 1
            body, _ = render("\n".join(q), link)
            cls = ' class="note"' if q and q[0].startswith("**Note") else ""
            out.append(f"<blockquote{cls}>{body}</blockquote>")
            continue
        if LIST_RE.match(line) and not buf:
            items = []  # (indent, ordered, text lines)
            while i < len(lines):
                m = LIST_RE.match(lines[i])
                if m:
                    items.append([len(m.group(1)), m.group(2)[0].isdigit(), [m.group(3)]]); i += 1; continue
                if lines[i].strip() and lines[i].startswith(" ") and items:
                    items[-1][2].append(lines[i].strip()); i += 1; continue
                if not lines[i].strip() and i + 1 < len(lines) and (LIST_RE.match(lines[i + 1]) or (lines[i + 1].startswith("  ") and items)):
                    i += 1; continue
                break
            out.append(list_html(items, link))
            continue
        if not line.strip():
            para(buf); buf = []; i += 1; continue
        buf.append(line); i += 1
    para(buf)
    return "\n".join(out), heads

def list_html(items, link):
    base = items[0][0]
    tag = "ol" if items[0][1] else "ul"
    h, k = f"<{tag}>", 0
    while k < len(items):
        ind, _, text = items[k]
        h += "<li>" + inline(" ".join(text), link)
        sub = []
        while k + 1 < len(items) and items[k + 1][0] > base:
            sub.append(items[k + 1]); k += 1
        if sub: h += list_html(sub, link)
        h += "</li>"
        k += 1
    return h + f"</{tag}>"

# ── pages ────────────────────────────────────────────────────────────────────

def front(text):
    meta = {}
    if text.startswith("---\n"):
        end = text.index("\n---", 4)
        for l in text[4:end].split("\n"):
            if ":" in l:
                k, v = l.split(":", 1)
                meta[k.strip()] = v.strip().strip('"')
        text = text[end + 4:].lstrip("\n")
    return meta, text

def load_docs():
    pages = []
    for f in sorted(os.listdir(DOCS)):
        if not f.endswith(".md"): continue
        meta, body = front(open(os.path.join(DOCS, f), encoding="utf-8").read())
        slug = f[:-3]
        pages.append({"file": f, "slug": slug, "title": meta.get("title", slug), "description": meta.get("description", ""),
                      "section": meta.get("section", "Guide"), "order": int(meta.get("order", 999)), "body": body})
    pages.sort(key=lambda p: (p["order"], p["slug"]))
    return pages

def url_of(base, slug):
    return f"{base}docs/" if slug == "index" else f"{base}docs/{slug}/"

def make_link(base, slugs):
    def link(href):
        if re.match(r"^[a-z]+:", href) or href.startswith("#"): return href
        path, _, frag = href.partition("#")
        frag = "#" + frag if frag else ""
        if path.endswith(".md"):
            name = os.path.basename(path)[:-3]
            if path.startswith("../") or name not in slugs:  # outside docs: on GitHub
                return f"{REPO}/blob/main/{os.path.normpath(os.path.join('docs', path))}{frag}"
            return url_of(base, name) + frag
        return href
    return link

def shot(name):
    p = os.path.join(SITE, "shots", name + ".html")
    if not os.path.exists(p): return f"<!-- no shot {name} -->"
    return '<figure class="window"><div class="bar"><i></i><i></i><i></i></div>' + open(p, encoding="utf-8").read() + "</figure>"

def cast(base, name, title, caption):
    """A demo: site/casts/<name>.cast (maya grid frames, by tools/zero_cast), played
    by assets/player.js; a still of its last frame is the picture until it loads."""
    if not os.path.exists(os.path.join(SITE, "casts", name + ".cast")): return f"<!-- no cast {name} -->"
    alt = html.escape(caption, quote=True)
    gif = f'<img src="{base}demos/{name}.png" alt="{alt}" loading="lazy">' if os.path.exists(os.path.join(SITE, "demos", name + ".png")) else ""
    return (f'<figure class="cast" data-src="{base}casts/{name}.cast.gz" data-alt="{alt}">'
            f'<div class="win"><div class="top"><i></i><i></i><i></i><span>zero · {html.escape(title)}</span></div>'
            f'<div class="screen">{gif}</div>'
            f'<div class="ctl"><button class="play" aria-label="Play or pause"></button><span class="progress"><b><i></i></b></span></div></div>'
            f'<figcaption>{html.escape(caption)}</figcaption></figure>')

def layout(base, title, desc, body, current="", canonical=""):
    t = open(os.path.join(SITE, "layout.html"), encoding="utf-8").read()
    return (t.replace("{{base}}", base).replace("{{title}}", html.escape(title)).replace("{{description}}", html.escape(desc))
             .replace("{{body}}", body).replace("{{canonical}}", canonical).replace("{{year}}", str(date.today().year))
             .replace(f'data-nav="{current}"', f'data-nav="{current}" aria-current="page"'))

def doc_page(base, page, pages, link):
    content, heads = render(page["body"], link)
    nav = ""
    for sec in SECTIONS:
        ps = [p for p in pages if p["section"] == sec]
        if not ps: continue
        nav += f'<div class="group"><h4>{sec}</h4>'
        for p in ps:
            cur = ' aria-current="page"' if p["slug"] == page["slug"] else ""
            nav += f'<a href="{url_of(base, p["slug"])}"{cur}>{html.escape(p["title"])}</a>'
        nav += "</div>"
    toc = "".join(f'<a class="l{lvl}" href="#{hid}">{txt}</a>' for lvl, hid, txt in heads if lvl in (2, 3))
    k = pages.index(page)
    prev_ = pages[k - 1] if k > 0 else None
    next_ = pages[k + 1] if k + 1 < len(pages) else None
    pn = '<nav class="pager">'
    pn += f'<a class="prev" href="{url_of(base, prev_["slug"])}"><small>previous</small>{html.escape(prev_["title"])}</a>' if prev_ else "<span></span>"
    pn += f'<a class="next" href="{url_of(base, next_["slug"])}"><small>next</small>{html.escape(next_["title"])}</a>' if next_ else "<span></span>"
    pn += "</nav>"
    edit = f'<a class="edit" href="{REPO}/edit/main/docs/{page["file"]}">Edit this page</a>'
    body = (f'<div class="docs"><aside class="sidebar"><button class="menu-toggle" aria-label="Pages">☰ pages</button><nav>{nav}</nav></aside>'
            f'<article class="prose">{content}{pn}{edit}</article>'
            f'<aside class="toc">{"<h4>On this page</h4>" + toc if toc else ""}</aside></div>')
    return layout(base, page["title"] + " · zero", page["description"], body, "docs")

def search_index(pages, base):
    idx = []
    for p in pages:
        content, heads = render(p["body"], lambda h: h)
        text = re.sub(r"<[^>]+>", " ", content)
        text = html.unescape(re.sub(r"\s+", " ", text))
        idx.append({"t": p["title"], "u": url_of(base, p["slug"]), "d": p["description"], "s": p["section"],
                    "h": [[hid, html.unescape(txt)] for lvl, hid, txt in heads if lvl in (2, 3)], "x": text[:6000]})
    return idx

# ── home ─────────────────────────────────────────────────────────────────────

def bars(rows, unit, fmt):
    top = max(v for _, v, _ in rows)
    h = '<div class="bars">'
    for name, v, note in rows:
        w = max(0.6, 100 * v / top)
        cls = "me" if name == "zero" else ""
        h += (f'<div class="row {cls}"><span class="name">{name}</span><span class="track"><span class="fill" style="width:{w:.1f}%"></span></span>'
              f'<span class="val">{fmt(v)}{unit}</span><span class="note">{note}</span></div>')
    return h + "</div>"

def home(base):
    b = json.load(open(os.path.join(SITE, "bench.json")))
    tp = sorted(b["cat_s"].items(), key=lambda kv: kv[1])
    lat = sorted(b["echo_us"].items(), key=lambda kv: kv[1])
    zero_tp = b["cat_s"]["zero"]
    notes = b.get("notes", {})
    tput = bars([(n, v, notes.get(n, "" if n == "plain shell" else f'{v / zero_tp:.1f}× zero')) for n, v in tp], " s", lambda v: f"{v:.2f}")
    echo = bars([(n, v, "") for n, v in lat], " µs", lambda v: f"{v:.0f}")
    t = open(os.path.join(SITE, "home.html"), encoding="utf-8").read()
    t = re.sub(r"\{\{shot:(\w+)\}\}", lambda m: shot(m.group(1)), t)
    t = re.sub(r"\{\{cast:(\w+)\|([^|}]*)\|([^}]*)\}\}", lambda m: cast(base, m.group(1), m.group(2), m.group(3)), t)
    t += f'\n<script src="{base}assets/player.js" defer></script>'
    t = (t.replace("{{bench:cat}}", tput).replace("{{bench:echo}}", echo).replace("{{bench:mb}}", str(b["mb"]))
          .replace("{{bench:machine}}", html.escape(b["machine"])).replace("{{bench:date}}", b["date"]).replace("{{base}}", base))
    return layout(base, "zero — terminal tabs that survive, scrollback that's yours",
                  "zero gives your terminal tabs that keep running when you close it, without taking over your scrollback.", t, "home")

# ── build ────────────────────────────────────────────────────────────────────

SHOTS = {  # name -> (cols, rows, script)
    "hero": (92, 13, """sh mkdir -p src/zero/src src/zero/docs api && cd src/zero && git init -q -b main && printf 'x\\n' > src/view.cpp && printf 'x\\n' > README.md && git add -A && git -c user.email=a@b -c user.name=a commit -qm init && printf 'y\\n' >> src/view.cpp && printf 'z\\n' > src/theme.cpp
type cd ~/src/zero && clear\\r
wait 300
prefix c
wait 400
type cd ~/api && clear && echo listening on :8080\\r
wait 300
prefix p
wait 500
type git status --short\\r
wait 300
type ls\\r
wait 900"""),
    "switch": (96, 9, """sh mkdir -p src/zero api
history 40
type cd ~/src/zero && clear && echo building zero...\\r
wait 300
prefix c
wait 400
type cd ~/api && echo serving api on :8080\\r
wait 300
prefix ,
wait 200
type api\\r
wait 300
prefix p
wait 600
type echo back in zero\\r
wait 300
prefix n
wait 600"""),
    "menu": (100, 24, """sh mkdir -p src/zero api notes
type cd ~/src/zero && clear && echo ready\\r
wait 300
prefix c
wait 300
type cd ~/api && clear\\r
wait 300
prefix c
wait 300
type cd ~/notes && clear\\r
wait 300
prefix s
wait 1200"""),
    "panes": (100, 20, """type clear && seq 1 5\\r
wait 300
prefix |
wait 700
type clear && echo right pane\\r
wait 300
prefix -
wait 700
type clear && echo below\\r
wait 900"""),
    "themes": (100, 26, """type clear\\r
wait 300
prefix o
wait 500
type \\e[B
wait 150
type \\e[B
wait 150
type \\r
wait 600
type \\e[B
wait 150
type \\e[B
wait 150
type \\e[B
wait 1200"""),
}

def take_shots(shot_bin, zero_bin):
    os.makedirs(os.path.join(SITE, "shots"), exist_ok=True)
    for name, (c, r, script) in SHOTS.items():
        sp = os.path.join(SITE, "shots", name + ".txt")
        open(sp, "w").write(script.replace("\\\\", "\\") + "\n")
        out = subprocess.run([shot_bin, zero_bin, str(c), str(r), sp], capture_output=True, text=True, timeout=60).stdout
        open(os.path.join(SITE, "shots", name + ".html"), "w", encoding="utf-8").write(out)
        os.remove(sp)
        print("shot", name, len(out), "bytes")

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(ROOT, "_site"))
    ap.add_argument("--base", default="/zero/")
    ap.add_argument("--shots", nargs=2, metavar=("ZERO_SHOT", "ZERO"))
    a = ap.parse_args()
    if a.shots: take_shots(*a.shots)
    base = a.base if a.base.endswith("/") else a.base + "/"
    shutil.rmtree(a.out, ignore_errors=True)
    os.makedirs(a.out)
    shutil.copytree(os.path.join(SITE, "assets"), os.path.join(a.out, "assets"))
    # the demos: casts gzipped (the player inflates them; Pages serves them
    # as they are), and their stills
    os.makedirs(os.path.join(a.out, "casts"))
    for f in sorted(os.listdir(os.path.join(SITE, "casts"))) if os.path.isdir(os.path.join(SITE, "casts")) else []:
        if f.endswith(".cast"):
            with open(os.path.join(SITE, "casts", f), "rb") as src:
                open(os.path.join(a.out, "casts", f + ".gz"), "wb").write(gzip.compress(src.read(), 9, mtime=0))
    if os.path.isdir(os.path.join(SITE, "demos")):
        shutil.copytree(os.path.join(SITE, "demos"), os.path.join(a.out, "demos"), ignore=shutil.ignore_patterns("*.gif"))
    pages = load_docs()
    slugs = {p["slug"] for p in pages}
    link = make_link(base, slugs)
    for p in pages:
        d = os.path.join(a.out, "docs") if p["slug"] == "index" else os.path.join(a.out, "docs", p["slug"])
        os.makedirs(d, exist_ok=True)
        open(os.path.join(d, "index.html"), "w", encoding="utf-8").write(doc_page(base, p, pages, link))
    open(os.path.join(a.out, "index.html"), "w", encoding="utf-8").write(home(base))
    nf = layout(base, "Not found · zero", "", f'<section class="notfound"><pre>404</pre><p>No page here. <a href="{base}docs/">The manual</a> or <a href="{base}">home</a>.</p></section>', "")
    open(os.path.join(a.out, "404.html"), "w", encoding="utf-8").write(nf)
    json.dump(search_index(pages, base), open(os.path.join(a.out, "assets", "search.json"), "w"), ensure_ascii=False, separators=(",", ":"))
    site = "https://1ay1.github.io" + base
    urls = [site] + [site + ("docs/" if p["slug"] == "index" else f'docs/{p["slug"]}/') for p in pages]
    open(os.path.join(a.out, "sitemap.xml"), "w").write('<?xml version="1.0" encoding="UTF-8"?>\n<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">'
                                                         + "".join(f"<url><loc>{u}</loc></url>" for u in urls) + "</urlset>\n")
    open(os.path.join(a.out, "robots.txt"), "w").write(f"User-agent: *\nAllow: /\nSitemap: {site}sitemap.xml\n")
    open(os.path.join(a.out, ".nojekyll"), "w").write("")
    print(f"site: {len(pages)} pages -> {a.out}")

if __name__ == "__main__":
    main()
