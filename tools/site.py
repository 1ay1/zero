#!/usr/bin/env python3
"""Build zero's website: the manual (docs/*.md) and a home page, as static
HTML in one folder. No dependencies but Python 3.

    python3 tools/site.py                    # -> _site/
    python3 tools/site.py --out DIR --base /        # served at the root of its host
    python3 tools/site.py --out DIR --base /zero/ --redirect https://zero.xibe.ai
                                                    # the old GitHub Pages address: every page forwards

The pages are written in a plain Markdown subset (see docs/contributing.md);
this file turns that into HTML. The home page's demos are zero itself:
site/casts/*.cast, recorded by tools/demos.sh and committed, so the site
builds without zero.
"""
import argparse, gzip, html, json, os, re, shutil, subprocess, sys
from datetime import date

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
DOCS = os.path.join(ROOT, "docs")
SITE = os.path.join(ROOT, "site")
REPO = "https://github.com/1ay1/zero"
SITE_URL = "https://zero.xibe.ai"   # where the site is served; --url overrides
SECTIONS = ["Start", "Guide", "Concepts", "Project", "Design notes"]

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
# a line that is only a recording's GIF: ![caption](../site/demos/name.gif)
CAST_LINE = re.compile(r"^!\[(.*)\]\((?:\.\./)?site/demos/([\w-]+)\.gif\)$")
SITE_BASE = ["/"]  # (set by main: where the site lives)

def render(md, link):
    """Markdown -> (html, headings[(level, id, text)])."""
    lines = md.split("\n")
    out, heads, i = [], [], 0
    def para(buf):
        if buf: out.append("<p>" + inline(" ".join(l.strip() for l in buf), link) + "</p>")
    buf = []
    while i < len(lines):
        line = lines[i]
        cast = CAST_LINE.match(line.strip())
        if cast and os.path.exists(os.path.join(SITE, "casts", cast.group(2) + ".cast")):
            # a recording: the GIF on GitHub, the live player here
            para(buf); buf = []
            out.append(cast_figure(SITE_BASE[0], [(cast.group(2), cast.group(1).replace("\\]", "]"))]))
            i += 1; continue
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
        pages.append({"file": f, "slug": slug, "title": meta.get("title", slug), "seo_title": meta.get("seo_title", ""), "description": meta.get("description", ""),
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
        if path.startswith("diagrams/"):  # docs/diagrams/*.svg: published under /docs/diagrams/
            return f"{base}docs/{path}{frag}"
        return href
    return link

DEMOS = [  # (name, caption): the home page's demo box -- one recording that shows it all
    ("zero", "tests run in tab 1; vim opens in tab 2; ^B b shows the tests, live, in a frame beside it; "
             "^B d leaves, and zero comes back to everything, the tests further along"),
]

def demos(base):
    """One box (like agentty.org's replay): site/casts/*.cast, maya grid frames by
    tools/zero_cast, laid out as text by assets/player.js. A picker above it."""
    have = [(n, c) for n, c in DEMOS if os.path.exists(os.path.join(SITE, "casts", n + ".cast"))]
    if not have: return ""
    return cast_figure(base, have, "home-demo ")

def cast_figure(base, have, cls=""):
    """The player for recordings [(name, caption)]: a picker when there are several."""
    data = html.escape(json.dumps([{"name": n, "src": f"{base}casts/{n}.cast.gz", "caption": c} for n, c in have]), quote=True)
    picks = "".join(f'<button type="button">{n}</button>' for n, _ in have) if len(have) > 1 else ""
    pick_row = f'<div class="demo-pick" role="tablist" aria-label="Demos">{picks}</div>' if picks else ""
    return (f'<figure class="{cls}demo" data-casts="{data}">'
            f'{pick_row}'
            f'<div class="replay"><div class="replay-screen"></div><kbd class="keycap"></kbd></div>'
            f'<div class="scrub" aria-hidden="true"><i></i></div>'
            f'<figcaption class="demo-caption">{html.escape(have[0][1])}</figcaption></figure>')

# zero in the font's own block characters: agentty's logo, zero's letters
LOGO = """▀▀▀█ █▀▀▀ █▀▀▄ ▄▀▀▄
 ▄▀  █▀▀  █▀▀▄ █  █
█▄▄▄ █▄▄▄ █  █ ▀▄▄▀"""

def version():
    try:
        return subprocess.run(["git", "describe", "--tags", "--abbrev=0"], cwd=ROOT, capture_output=True, text=True, timeout=10).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return ""

VERSION = version()

def file_date(path):
    """The date a file last changed in git (YYYY-MM-DD), or "" without history:
    a sitemap lastmod must be a real date or it is ignored."""
    try:
        return subprocess.run(["git", "log", "-1", "--format=%cs", "--", path], cwd=ROOT, capture_output=True, text=True, timeout=10).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return ""

def doc_jsonld(canon, page, modified):
    """TechArticle + BreadcrumbList for a manual page (Google's rich results)."""
    home = canon.split("/docs/")[0] + "/"
    crumbs = [("zero", home), ("Docs", home + "docs/")]
    if page["slug"] != "index":
        crumbs.append((page["title"], canon))
    art = {"@context": "https://schema.org", "@type": "TechArticle", "headline": page["title"],
           "description": page["description"], "url": canon, "mainEntityOfPage": canon,
           "inLanguage": "en", "articleSection": page["section"],
           "author": {"@type": "Person", "name": "Ayush Bhat"},
           "publisher": {"@type": "Organization", "name": "zero", "url": home},
           "image": home + "assets/og.png"}
    if modified:
        art["dateModified"] = modified
    bc = {"@context": "https://schema.org", "@type": "BreadcrumbList",
          "itemListElement": [{"@type": "ListItem", "position": i + 1, "name": n, "item": u} for i, (n, u) in enumerate(crumbs)]}
    return "".join('<script type="application/ld+json">' + json.dumps(d, ensure_ascii=False).replace("</", "<\\/") + "</script>" for d in (art, bc))

def asset_hash(name):
    """A page names its CSS and JS by content: Pages caches each file for 10
    minutes on its own, and an old page with a new stylesheet renders broken."""
    import hashlib
    return hashlib.sha256(open(os.path.join(SITE, "assets", name), "rb").read()).hexdigest()[:10]

def home_jsonld():
    """The home page's structured data: the site, and the software it describes."""
    ver = VERSION.lstrip("v")
    app = {"@type": "SoftwareApplication", "@id": SITE_URL + "/#app", "name": "zero",
           "alternateName": "zero terminal multiplexer",
           "description": "A tmux alternative: persistent terminal tabs and frames that keep your terminal's own scrollback, mouse and search. Inline or fullscreen, over ssh, on Linux, macOS and Windows.",
           "applicationCategory": "DeveloperApplication", "applicationSubCategory": "Terminal multiplexer",
           "operatingSystem": "Linux, macOS, Windows", "url": SITE_URL + "/",
           "downloadUrl": "https://github.com/1ay1/zero/releases/latest",
           "installUrl": SITE_URL + "/docs/install/",
           "codeRepository": "https://github.com/1ay1/zero", "license": "https://opensource.org/licenses/MIT",
           "isAccessibleForFree": True, "screenshot": SITE_URL + "/assets/og.png",
           "featureList": ["Persistent tabs and shells that survive closing the terminal or losing ssh",
                           "Your terminal's own scrollback, search, selection and mouse: no copy mode",
                           "Inline under your prompt, or fullscreen with split frames",
                           "Native on Linux, macOS and Windows (ConPTY)",
                           "Settings in a menu, applied live"],
           "offers": {"@type": "Offer", "price": "0", "priceCurrency": "USD"},
           "author": {"@type": "Person", "name": "Ayush Bhat", "url": "https://github.com/1ay1"},
           "sameAs": ["https://github.com/1ay1/zero"]}
    if ver:
        app["softwareVersion"] = ver
    site = {"@type": "WebSite", "@id": SITE_URL + "/#site", "name": "zero", "url": SITE_URL + "/",
            "description": "Documentation and downloads for zero, persistent terminal tabs with native scrollback.",
            "inLanguage": "en", "publisher": {"@type": "Person", "name": "Ayush Bhat"}}
    return '<script type="application/ld+json">' + json.dumps({"@context": "https://schema.org", "@graph": [site, app]}, ensure_ascii=False).replace("</", "<\\/") + "</script>"


ROBOTS = "index, follow, max-image-preview:large, max-snippet:-1, max-video-preview:-1"

def layout(base, title, desc, body, current="", canonical="", jsonld="", robots=ROBOTS, ogtype="website", extra=""):
    t = open(os.path.join(SITE, "layout.html"), encoding="utf-8").read()
    if not canonical:  # no canonical (the 404 page): leave the tags out rather than emit empty ones
        t = "".join(l for l in t.splitlines(True) if "{{canonical}}" not in l)
    return (t.replace("{{base}}", base).replace("{{title}}", html.escape(title)).replace("{{description}}", html.escape(desc))
             .replace("{{body}}", body).replace("{{extra}}", extra).replace("{{robots}}", robots).replace("{{ogtype}}", ogtype).replace("{{jsonld}}", jsonld).replace("{{site}}", SITE_URL).replace("{{canonical}}", canonical).replace("{{year}}", str(date.today().year))
             .replace("{{version}}", html.escape(VERSION))
             .replace("{{v:style.css}}", asset_hash("style.css")).replace("{{v:site.js}}", asset_hash("site.js"))
             .replace(f'data-nav="{current}"', f'data-nav="{current}" aria-current="page"'))

def doc_page(base, page, pages, link):
    content, heads = render(page["body"], link)
    nav = ""
    for sec in SECTIONS:
        ps = [p for p in pages if p["section"] == sec]
        if not ps: continue
        nav += f'<div class="group"><p class="side-title">{sec}</p>'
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
            '<aside class="toc">' + ('<p class="side-title">On this page</p>' + toc if toc else '') + '</aside></div>')
    if 'class="demo"' in content:  # a recording on the page: the player
        body += f'\n<script src="{base}assets/player.js?v={asset_hash("player.js")}" defer></script>'
    slug = page["slug"]
    canon = SITE_URL + base + ("docs/" if slug == "index" else f"docs/{slug}/")
    mod = file_date(os.path.join("docs", page["file"]))
    extra = f'<meta property="article:section" content="{html.escape(page["section"])}">\n<meta property="article:author" content="Ayush Bhat">\n'
    if mod:
        extra += f'<meta property="article:modified_time" content="{mod}">\n'
    return layout(base, page["seo_title"] or page["title"] + " · zero", page["description"], body, "docs", canon,
                  doc_jsonld(canon, page, mod), ogtype="article", extra=extra)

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

def bars(rows, fmt, notes={}):
    """agentty's bars: a name, a thin bar, the value, and × against zero."""
    top = max(v for _, v in rows)
    me = dict(rows)["zero"]
    h = "<ol>"
    for name, v in rows:
        w = max(1.2, 100 * v / top)
        us = name == "zero"
        x = "" if us or v <= me else f' <span class="x">{v / me:.1f}×</span>'
        if name in notes: x += f' <span class="x">· {html.escape(notes[name])}</span>'
        cls = ' class="is-us"' if us else ""
        h += (f'<li{cls}><span class="bench-name">{html.escape(name)}</span>'
              f'<span class="bench-bar"><i style="width:{w:.1f}%"></i><b>{fmt(v)}</b>{x}</span></li>')
    return h + "</ol>"

def home(base):
    b = json.load(open(os.path.join(SITE, "bench.json")))
    tp = sorted(b["cat_s"].items(), key=lambda kv: kv[1])
    lat = sorted(b["echo_us"].items(), key=lambda kv: kv[1])
    tput = bars(tp, lambda v: f"{v * 1000:.0f} ms" if v < 1 else f"{v:.1f} s", b.get("notes", {}))
    echo = bars(lat, lambda v: f"{v:.0f} µs")
    t = open(os.path.join(SITE, "home.html"), encoding="utf-8").read()
    t = t.replace("{{demos}}", demos(base)).replace("{{logo}}", LOGO)
    t += f'\n<script src="{base}assets/player.js?v={asset_hash("player.js")}" defer></script>'
    t = (t.replace("{{bench:cat}}", tput).replace("{{bench:echo}}", echo).replace("{{bench:mb}}", str(b["mb"]))
          .replace("{{bench:machine}}", html.escape(b["machine"])).replace("{{bench:date}}", b["date"]).replace("{{base}}", base))
    return layout(base, "zero — tmux alternative: persistent tabs, native scrollback",
                  "zero is a tmux alternative: persistent terminal tabs and frames that keep your terminal's own scrollback, search and mouse. Linux, macOS, Windows, over ssh.", t, "home",
                  SITE_URL + base, home_jsonld())

# ── build ────────────────────────────────────────────────────────────────────

def main():
    global SITE_URL
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(ROOT, "_site"))
    ap.add_argument("--base", default="/")
    ap.add_argument("--url", help="public origin the site is served from (default %s)" % SITE_URL)
    ap.add_argument("--redirect", metavar="URL", help="instead of the site, write a stub for every page that forwards to the same page under URL")
    a = ap.parse_args()
    if a.url: SITE_URL = a.url.rstrip("/")
    base = a.base if a.base.endswith("/") else a.base + "/"
    SITE_BASE[0] = base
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
    if os.path.isdir(os.path.join(DOCS, "diagrams")):
        shutil.copytree(os.path.join(DOCS, "diagrams"), os.path.join(a.out, "docs", "diagrams"))
    pages = load_docs()
    slugs = {p["slug"] for p in pages}
    link = make_link(base, slugs)
    for p in pages:
        d = os.path.join(a.out, "docs") if p["slug"] == "index" else os.path.join(a.out, "docs", p["slug"])
        os.makedirs(d, exist_ok=True)
        open(os.path.join(d, "index.html"), "w", encoding="utf-8").write(doc_page(base, p, pages, link))
    open(os.path.join(a.out, "index.html"), "w", encoding="utf-8").write(home(base))
    nf = layout(base, "Page not found · zero", "This page does not exist. The zero manual and home page are one click away.", f'<section class="notfound"><pre>404</pre><p>No page here. <a href="{base}docs/">The manual</a> or <a href="{base}">home</a>.</p></section>', "", "", "", robots="noindex, follow")
    open(os.path.join(a.out, "404.html"), "w", encoding="utf-8").write(nf)
    json.dump(search_index(pages, base), open(os.path.join(a.out, "assets", "search.json"), "w"), ensure_ascii=False, separators=(",", ":"))
    site = SITE_URL + base
    urls = [(site, file_date("site/home.html"))] + [
        (site + ("docs/" if p["slug"] == "index" else f'docs/{p["slug"]}/'), file_date(os.path.join("docs", p["file"]))) for p in pages]
    open(os.path.join(a.out, "sitemap.xml"), "w").write('<?xml version="1.0" encoding="UTF-8"?>\n<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">'
                                                         + "".join(f"<url><loc>{u}</loc>" + (f"<lastmod>{d}</lastmod>" if d else "") + "</url>" for u, d in urls) + "</urlset>\n")
    open(os.path.join(a.out, "robots.txt"), "w").write(f"User-agent: *\nAllow: /\nSitemap: {site}sitemap.xml\n")
    root_files(a.out, base, pages)
    open(os.path.join(a.out, ".nojekyll"), "w").write("")
    if a.redirect:
        redirect_stubs(a.out, base, a.redirect.rstrip("/"))
    print(f"site: {len(pages)} pages -> {a.out}")

def root_files(out, base, pages):
    """favicon.ico where crawlers look for it, the web manifest, llms.txt (a
    plain index of the manual for language models), and the IndexNow key."""
    shutil.copy(os.path.join(SITE, "assets", "favicon.ico"), os.path.join(out, "favicon.ico"))
    json.dump({"name": "zero", "short_name": "zero", "description": "Persistent terminal tabs with native scrollback",
               "start_url": base, "scope": base, "display": "browser", "background_color": "#1d2021", "theme_color": "#1d2021",
               "icons": [{"src": base + "assets/icon-192.png", "sizes": "192x192", "type": "image/png"},
                         {"src": base + "assets/icon-512.png", "sizes": "512x512", "type": "image/png"},
                         {"src": base + "assets/favicon.svg", "sizes": "any", "type": "image/svg+xml"}]},
              open(os.path.join(out, "manifest.webmanifest"), "w"), indent=1)
    site = SITE_URL + base
    by_sec = {}
    for p in pages:
        by_sec.setdefault(p["section"], []).append(p)
    lines = ["# zero", "",
             "> zero adds persistent tabs to your terminal and keeps your terminal's own scrollback, search and mouse working: a tmux alternative for Linux, macOS and Windows, inline under your prompt or fullscreen, over ssh. MIT licensed, written in C++26.", "",
             f"- Source: {REPO}", f"- Install: {site}docs/install/", f"- Releases: {REPO}/releases", ""]
    for sec in SECTIONS:
        if sec not in by_sec: continue
        lines.append(f"## {sec}")
        for p in by_sec[sec]:
            lines.append(f"- [{p['title']}]({site}{url_of(base, p['slug'])[len(base):]}): {p['description']}")
        lines.append("")
    open(os.path.join(out, "llms.txt"), "w").write("\n".join(lines))
    full = lines[:5]
    for p in pages:
        full += ["", f"<!-- {site}{url_of(base, p['slug'])[len(base):]} -->", f"# {p['title']}", "", p["body"].strip()]
    open(os.path.join(out, "llms-full.txt"), "w").write("\n".join(full) + "\n")
    for f in os.listdir(SITE):  # the IndexNow key: <32 hex>.txt, public by design
        if re.fullmatch(r"[0-9a-f]{32}\.txt", f):
            shutil.copy(os.path.join(SITE, f), os.path.join(out, f))

def redirect_stubs(out, base, target):
    """The old address keeps working: every page becomes a stub that points
    search engines (canonical) and browsers (refresh) at the same page on the
    new host. Assets are dropped; nothing there is served any more."""
    for dp, dn, fn in os.walk(out):
        for f in fn:
            if not f.endswith(".html"):
                continue
            path = os.path.join(dp, f)
            rel = os.path.relpath(path, out).replace(os.sep, "/")
            rel = "" if rel == "index.html" else rel[:-len("index.html")] if rel.endswith("/index.html") else ""
            dest = target + "/" + rel
            open(path, "w", encoding="utf-8").write(
                '<!doctype html><html lang="en"><head><meta charset="utf-8"><title>zero moved</title>'
                f'<link rel="canonical" href="{dest}"><meta http-equiv="refresh" content="0; url={dest}">'
                '</head><body>'
                f'<p>zero lives at <a href="{dest}">{dest}</a>.</p>'
                f'<script>location.replace({json.dumps(dest)} + location.hash)</script></body></html>\n')
    for d in ("assets", "casts", "demos"):
        shutil.rmtree(os.path.join(out, d), ignore_errors=True)
    shutil.rmtree(os.path.join(out, "docs", "diagrams"), ignore_errors=True)
    for f in ("sitemap.xml", "robots.txt"):
        if os.path.exists(os.path.join(out, f)):
            os.remove(os.path.join(out, f))

if __name__ == "__main__":
    main()
