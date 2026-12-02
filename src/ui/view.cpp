// zero's views, laid out with maya: the inline tab bar and the drop-down
// panel. maya does the layout (flexbox rows and columns, rounded card,
// chips) and records where every clickable box landed (`| hit(id)`); the
// result is rasterized into a ui::Canvas -- cells plus a hit map -- which
// zero places at whatever terminal row the bar currently sits on.
//
// Catppuccin Mocha throughout.

#include <algorithm>
#include <cstdlib>

#include <maya/maya.hpp>
#include <maya/render/renderer.hpp>

#include "zero/client/keys.hpp"
#include "zero/ui/inline.hpp"

namespace zero::ui {

namespace {

namespace m = ::maya;
using m::Element;
using m::dsl::hstack;
using m::dsl::vstack;

// ── palette ───────────────────────────────────────────────────────────────
namespace c {
constexpr std::uint32_t crust = 0x11111b, mantle = 0x181825, base = 0x1e1e2e, surface0 = 0x313244,
                        surface1 = 0x45475a, surface2 = 0x585b70, overlay0 = 0x6c7086, overlay1 = 0x7f849c,
                        subtext0 = 0xa6adc8, subtext1 = 0xbac2de, text = 0xcdd6f4, mauve = 0xcba6f7,
                        lavender = 0xb4befe, blue = 0x89b4fa, sapphire = 0x74c7ec, teal = 0x94e2d5,
                        green = 0xa6e3a1, yellow = 0xf9e2af, peach = 0xfab387, red = 0xf38ba8, pink = 0xf5c2e7;
}  // namespace c

// The accent (a setting): set at the top of bar() / panel().
thread_local std::uint32_t acc = c::mauve, acc2 = c::pink;

m::Color col(std::uint32_t rgb) {
    return m::Color::rgb(static_cast<std::uint8_t>(rgb >> 16), static_cast<std::uint8_t>(rgb >> 8),
                         static_cast<std::uint8_t>(rgb));
}

m::Style ink(std::uint32_t fg, std::uint32_t bg, bool bold = false) {
    return m::Style{}.with_fg(col(fg)).with_bg(col(bg)).with_bold(bold);
}

m::HitId hid(Target t) {
    return t.hit == Hit::none ? 0 : m::hit_id(static_cast<std::uint32_t>(t.hit), static_cast<std::uint32_t>(t.index));
}

Target target_of(m::HitId id) {
    return {static_cast<Hit>(m::hit_kind(id)), static_cast<int>(static_cast<std::int32_t>(m::hit_index(id)))};
}

/// One run of text in one style, optionally a click target.
Element span(std::string s, m::Style st, Target t = {}) {
    Element e = m::dsl::text(std::move(s), st, m::TextWrap::NoWrap).build();
    if (t.hit == Hit::none) return e;
    return (std::move(e) | m::dsl::hit(hid(t))).build();
}

/// A box of exactly `w` columns holding `kids`, on `bg`.
Element cell_box(int w, std::uint32_t bg, std::vector<Element> kids, Target t = {}) {
    Element e = hstack().width(m::Dimension::fixed(std::max(w, 0))).bg(col(bg))(std::move(kids));
    if (t.hit == Hit::none) return e;
    return (std::move(e) | m::dsl::hit(hid(t))).build();
}

Element spacer(std::uint32_t bg) { return hstack().grow(1).bg(col(bg))(); }

std::uint32_t rgb_of(const std::optional<m::Color>& c, std::uint32_t dflt) {
    if (!c) return dflt;
    const auto lit = m::theme::native.resolve(*c).to_rgb();
    return (static_cast<std::uint32_t>(lit.r()) << 16) | (static_cast<std::uint32_t>(lit.g()) << 8) | lit.b();
}

/// Lay `root` out at w x h and rasterize it, with maya's hit regions as
/// the canvas's hit map.
Canvas raster(const Element& root, int w, int h, std::uint32_t fg0, std::uint32_t bg0) {
    Canvas cv(w, h, Style{fg0, bg0});
    if (w <= 0 || h <= 0) return cv;
    m::StylePool pool;
    m::Canvas mc{w, h, &pool};
    std::vector<m::layout::LayoutNode> nodes;
    m::render_tree(root, mc, pool, m::theme::native, nodes, false);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const m::Cell cell = mc.get(x, y);
            if (cell.width == 2) continue;  // right half of a wide glyph
            const m::Style& st = pool.get(cell.style_id);
            Style s{rgb_of(st.fg, fg0), rgb_of(st.bg, bg0), st.bold, st.dim, st.italic, st.underline};
            if (st.inverse) std::swap(s.fg, s.bg);
            const char32_t cp = cell.character == U'\0' ? U' ' : cell.character;
            cv.put(x, y, cp, cell.width == 1 ? 2 : 1, s);
        }
    }
    for (const auto& r : m::detail::hit_regions()) cv.hit_rect(r.x, r.y, r.w, r.h, target_of(r.id));
    return cv;
}

// ── text helpers ──────────────────────────────────────────────────────────

/// Cut `s` to `w` cells with an ellipsis.
std::string fit(std::string_view s, int w) {
    if (w <= 0) return {};
    if (text_width(s) <= w) return std::string(s);
    std::string out;
    int used = 0;
    for (std::size_t i = 0; i < s.size();) {
        std::size_t n = 1;
        const auto b = static_cast<unsigned char>(s[i]);
        if (b >= 0xF0) n = 4;
        else if (b >= 0xE0) n = 3;
        else if (b >= 0xC0) n = 2;
        n = std::min(n, s.size() - i);
        const int cw = text_width(s.substr(i, n));
        if (used + cw > w - 1) break;
        out.append(s.substr(i, n));
        used += cw;
        i += n;
    }
    return out + "…";
}

std::string pad(std::string s, int w) {
    const int tw = text_width(s);
    if (tw < w) s.append(static_cast<std::size_t>(w - tw), ' ');
    return s;
}

std::string pretty_cwd(std::string cwd) {
    if (cwd.starts_with("file://")) {
        const auto slash = cwd.find('/', 7);
        cwd = slash == cwd.npos ? std::string{} : cwd.substr(slash);
    }
    if (const char* home = std::getenv("HOME"); home && *home && cwd.starts_with(home))
        cwd = "~" + cwd.substr(std::string_view(home).size());
    return cwd;
}

std::string ago(std::int64_t then, std::int64_t now) {
    if (then <= 0 || now <= then) return "now";
    const auto s = (now - then) / 1000;
    if (s < 10) return "now";
    if (s < 60) return std::to_string(s) + "s";
    if (s < 3600) return std::to_string(s / 60) + "m";
    if (s < 86400) return std::to_string(s / 3600) + "h";
    return std::to_string(s / 86400) + "d";
}

bool is_shell(std::string_view p) {
    static constexpr std::string_view shells[] = {"bash", "zsh", "fish", "sh", "dash", "nu", "elvish", "xonsh", "ksh", "tcsh"};
    return p.empty() || std::ranges::find(shells, p) != std::end(shells);
}

/// What a tab is doing, in one word.
std::string activity(const proto::TabInfo& s) {
    if (!is_shell(s.program)) return s.program;
    return s.running ? "running" : "shell";
}

std::string prefix_label(char prefix) { return std::string("⌃") + static_cast<char>(prefix - 32); }

}  // namespace

// ── the bar ───────────────────────────────────────────────────────────────
//
//  ⚡ zero   1 work •   2 api ·nvim   3 logs !   ＋              ⌃B  menu
//
Canvas bar(const BarView& v, int width) {
    acc = v.accent;
    acc2 = v.accent2;
    const auto hov = [&](Target t) { return v.hover == t; };
    if (v.armed) {
        // ⌃B pressed: the bar becomes the keys, each a clickable chip
        std::vector<Element> row;
        row.push_back(span(" " + prefix_label(v.prefix) + " ", ink(c::crust, c::peach, true)));
        row.push_back(span(" ", ink(c::text, c::mantle)));
        int used = text_width(prefix_label(v.prefix)) + 3;
        int idx = 0;
        for (const auto& b : keys::bindings()) {
            const char key = b.keys[0];
            std::string what{b.help};
            if (const auto cut = what.find(':'); cut != what.npos) what = what.substr(0, cut);
            if (const auto p = what.find(" ("); p != what.npos) what.resize(p);
            if (what.ends_with(" you were in")) what.resize(what.size() - 12);
            if (what.ends_with(" this tab")) what.resize(what.size() - 9);
            if (what.ends_with(" tab")) what.resize(what.size() - 4);
            if (what.ends_with(" the screen")) what.resize(what.size() - 11);
            if (what == "new") what = "new tab";
            if (what == "redraw") continue;  // (rarely needed: keep the strip short)
            while (!what.empty() && what.back() == ' ') what.pop_back();
            const Target t{Hit::action, idx++};
            const int w = 3 + text_width(what) + 3;
            if (used + w > width - 12) break;
            const bool h = hov(t);
            row.push_back(span(std::string(" ") + key + " ", ink(c::crust, h ? acc2 : acc, true), t));
            row.push_back(span(" " + what + " ", ink(h ? c::text : c::subtext0, h ? c::surface1 : c::surface0), t));
            row.push_back(span(" ", ink(c::text, c::mantle)));
            used += w;
        }
        row.push_back(spacer(c::mantle));
        row.push_back(span("esc ", ink(c::overlay0, c::mantle)));
        const Element root = hstack().width(m::Dimension::fixed(width)).height(m::Dimension::fixed(1)).bg(col(c::mantle))(std::move(row));
        return raster(root, width, 1, c::subtext0, c::mantle);
    }
    static const std::vector<proto::TabInfo> none;
    const auto& list = v.window ? v.window->tabs : none;
    const int n = static_cast<int>(list.size());
    int cur = 0;
    for (int i = 0; i < n; ++i)
        if (list[static_cast<std::size_t>(i)].id == v.current_tab) cur = i;

    // ── right side, measured first: the tabs get what's left
    std::vector<Element> right;
    int rw = 0;
    const auto add_right = [&](std::string s, m::Style st, Target t = {}) {
        rw += text_width(s);
        right.push_back(span(std::move(s), st, t));
    };
    if (!v.toast.empty()) {
        add_right(" " + fit(v.toast, std::max(8, width / 3)) + " ", ink(c::crust, c::yellow, true));
        add_right(" ", ink(c::text, c::mantle));
    }
    if (v.lent && !v.active) {
        add_right(" ⇅ scrollback ", ink(c::blue, c::mantle, true));
        add_right(" ", ink(c::text, c::mantle));
    }
    const Target menu{Hit::logo, -1};
    if (v.active) {
        add_right("esc", ink(c::subtext1, c::mantle, true));
        add_right(" close ", ink(c::overlay1, c::mantle));
    } else {
        const bool h = hov(menu);
        add_right(" " + prefix_label(v.prefix) + " ", ink(h ? c::crust : c::text, h ? acc : c::surface1, true), menu);
        add_right(" menu ", ink(h ? c::text : c::overlay1, h ? c::surface0 : c::mantle, h), menu);
    }
    if (!v.clock.empty()) add_right("  " + std::string(v.clock) + " ", ink(c::overlay0, c::mantle));

    // ── left: the window (⚡ + its name), then its tabs, then ＋
    std::vector<Element> left;
    const Target logo{Hit::logo, -1};
    const std::string wname = v.window ? fit(v.window->name, 16) : std::string("zero");
    const std::string logo_s = v.active ? " ⚡ " + wname + " ✕ " : " ⚡ " + wname + " ▾ ";
    const int logo_w = text_width(logo_s);
    left.push_back(span(logo_s, ink(c::crust, acc, true), logo));
    left.push_back(span(" ", ink(c::text, c::mantle)));

    struct Tab {
        int i;
        std::string num, name, extra;
        std::uint32_t extra_fg;
        int w;
    };
    std::vector<Tab> tabs;
    for (int i = 0; i < n; ++i) {
        const auto& s = list[static_cast<std::size_t>(i)];
        Tab t{i, std::to_string(i + 1), fit(s.label, 18), "", c::overlay1, 0};
        const bool unseen = v.seen && i != cur &&
                            (!v.seen->contains(s.id) || v.seen->at(s.id) < s.active_ms);
        if (s.bell && i != cur) t.extra = " !", t.extra_fg = c::red;
        else if (s.running && i != cur) t.extra = " ◌", t.extra_fg = c::yellow;
        else if (unseen) t.extra = " •", t.extra_fg = c::peach;
        t.w = 1 + text_width(t.num) + 1 + text_width(t.name) + text_width(t.extra) + 1;
        tabs.push_back(std::move(t));
    }
    const int add_w = 4;
    const int room = width - logo_w - 1 - add_w - rw - 1;
    // the window of tabs shown: grow around the current one
    int first = 0, last = 0;  // [first, last)
    {
        int used = 0;
        first = last = std::clamp(cur, 0, std::max(n - 1, 0));
        if (n > 0 && tabs[static_cast<std::size_t>(cur)].w + 1 <= room) {
            used = tabs[static_cast<std::size_t>(cur)].w + 1;
            last = cur + 1;
            for (bool grew = true; grew;) {
                grew = false;
                if (last < n && used + tabs[static_cast<std::size_t>(last)].w + 1 <= room - 4) {
                    used += tabs[static_cast<std::size_t>(last++)].w + 1;
                    grew = true;
                }
                if (first > 0 && used + tabs[static_cast<std::size_t>(first - 1)].w + 1 <= room - 4) {
                    used += tabs[static_cast<std::size_t>(--first)].w + 1;
                    grew = true;
                }
            }
            if (last == n - 1 && used + tabs.back().w + 1 <= room) used += tabs[static_cast<std::size_t>(last++)].w + 1;
            if (first == 1 && used + tabs.front().w + 1 <= room) used += tabs[static_cast<std::size_t>(--first)].w + 1;
        }
    }
    if (first > 0) left.push_back(span("‹" + std::to_string(first) + " ", ink(c::overlay0, c::mantle), Target{Hit::tab, first - 1}));
    for (int k = first; k < last; ++k) {
        const Tab& t = tabs[static_cast<std::size_t>(k)];
        const bool is_cur = t.i == cur;
        const Target tg{Hit::tab, t.i}, close{Hit::tab_close, t.i};
        const bool h = hov(tg) || hov(close);
        const std::uint32_t bg = is_cur ? c::surface1 : h ? c::surface0 : c::mantle;
        std::vector<Element> kids;
        kids.push_back(span(" ", ink(c::text, bg)));
        if (h && !v.active) {
            // hovering offers ✕ in place of the number (same width: nothing moves)
            const bool hc = hov(close);
            kids.push_back(span(pad("✕", text_width(t.num)), ink(hc ? c::crust : c::red, hc ? c::red : bg, true), close));
        } else {
            kids.push_back(span(t.num, ink(is_cur ? acc : c::overlay0, bg, true)));
        }
        kids.push_back(span(" ", ink(c::text, bg)));
        kids.push_back(span(t.name, ink(is_cur ? c::text : h ? c::subtext1 : c::subtext0, bg, is_cur)));
        if (!t.extra.empty()) kids.push_back(span(t.extra, ink(t.extra_fg, bg, true)));
        kids.push_back(span(" ", ink(c::text, bg)));
        left.push_back(cell_box(t.w, bg, std::move(kids), tg));
        left.push_back(span(" ", ink(c::text, c::mantle)));
    }
    if (last < n) left.push_back(span(std::to_string(n - last) + "› ", ink(c::overlay0, c::mantle), Target{Hit::tab, last}));
    const Target add{Hit::add, -1};
    left.push_back(span(" ＋ ", ink(hov(add) ? c::crust : c::green, hov(add) ? c::green : c::mantle, true), add));

    std::vector<Element> row = std::move(left);
    row.push_back(spacer(c::mantle));
    for (auto& e : right) row.push_back(std::move(e));
    const Element root = hstack().width(m::Dimension::fixed(width)).height(m::Dimension::fixed(1)).bg(col(c::mantle))(std::move(row));
    Canvas cv = raster(root, width, 1, c::subtext0, c::mantle);
    // the logo pill: a mauve → pink sheen (brighter under the pointer)
    if (hov(logo) || v.active) cv.tint_bg(0, 0, logo_w, acc2, c::peach);
    else cv.tint_bg(0, 0, logo_w, acc, acc2);
    return cv;
}

// ── the panel ─────────────────────────────────────────────────────────────
//
//  ╭─ ⚡ zero  windows ──────────────────────────── 2 windows · 5 tabs  ✕ ─╮
//  │▌ ▣ work  · this window                         ✎ ✕ │ zero         │
//  │    │ 1 zero        nvim     ~/Projects/zero    now     │ $ make       │
//  │    ╰ 2 api         shell    ~/src/api           3m     │              │
//  │  ▢ logs · 1 tab                                        │              │
//  │  ＋ New window                                        │              │
//  │ ＋ Tab   ＋ Window   ✎ Rename   ⏏ Detach   ⌨ Keys      ↑↓ ↵ esc │
//  ╰──────────────────────────────────────────────────────────────────╯

int panel_height(int items, int program_rows) {
    const int want = 2 + items + 1 + 1 + 1;  // borders, rows, "new", footer, air
    const int cap = std::max(8, program_rows * 3 / 5);
    return std::clamp(want, 8, std::max(1, std::min(cap, program_rows)));
}

int panel_list_rows(int height) { return std::max(1, height - 3); }

namespace {

Element button(std::string label, std::uint32_t accent, Target t, bool hovered) {
    return span(" " + std::move(label) + " ", ink(hovered ? c::crust : accent, hovered ? accent : c::surface0, true), t);
}

Element keys_view(const PanelView& v, int inner_w, int rows) {
    std::vector<Element> lines;
    const std::string pk = prefix_label(v.prefix);
    const auto chip = [](std::string s, std::uint32_t fg, std::uint32_t bg) { return span(" " + s + " ", ink(fg, bg, true)); };
    const auto line = [&](std::vector<Element> keys_els, std::string_view what) {
        if (static_cast<int>(lines.size()) >= rows) return;
        std::vector<Element> kids;
        kids.push_back(span("  ", ink(c::text, c::base)));
        kids.push_back(cell_box(16, c::base, std::move(keys_els)));
        kids.push_back(span(fit(what, inner_w - 20), ink(c::text, c::base)));
        kids.push_back(spacer(c::base));
        lines.push_back(hstack().bg(col(c::base))(std::move(kids)));
    };
    const auto key_line = [&](std::string k, std::string_view what) {
        std::vector<Element> ks;
        ks.push_back(chip(pk, c::crust, acc));
        ks.push_back(span(" ", ink(c::text, c::base)));
        ks.push_back(chip(std::move(k), c::text, c::surface1));
        line(std::move(ks), what);
    };
    const auto mouse_line = [&](std::string what_mouse, std::string_view what) {
        std::vector<Element> ks;
        ks.push_back(span(std::move(what_mouse), ink(c::teal, c::base, true)));
        line(std::move(ks), what);
    };
    mouse_line("click", "a tab to switch · ＋ for a new tab · ⚡ for windows");
    mouse_line("hover a tab", "its ✕ closes it (asks first if something runs: ⚙)");
    mouse_line("wheel", "scrolls your terminal's own scrollback (over the tabs: switch)");
    mouse_line("drag · 2× · 3×", "select text, a word, a line: copied to the clipboard");
    mouse_line("shift + drag", "your terminal's own selection, as always");
    mouse_line("⚙ Settings", "colours, prefix key, bar position, clock, mouse, notifications");
    for (const auto& b : keys::bindings()) {
        std::string ks;
        for (char k : b.keys) {
            if (k == ' ') continue;
            if (!ks.empty()) ks += "/";
            ks += k;
        }
        key_line(ks, b.help);
    }
    key_line("1-9", "go to that tab");
    key_line(pk, "send " + pk + " to the program");
    while (static_cast<int>(lines.size()) < rows) lines.push_back(spacer(c::base));
    return vstack().grow(1).bg(col(c::base))(std::move(lines));
}

Element input_row(int list_w, std::string_view glyph, std::uint32_t accent, std::string_view input, std::string_view hint,
                  int indent = 0) {
    std::vector<Element> k;
    k.push_back(span("▌", ink(accent, c::surface0)));
    k.push_back(span(std::string(static_cast<std::size_t>(indent), ' ') + " " + std::string(glyph) + " ", ink(accent, c::surface0, true)));
    k.push_back(span(fit(input, list_w - 8 - indent - text_width(hint)), ink(c::text, c::surface0, true), Target{Hit::input, -1}));
    k.push_back(span("▏", ink(acc, c::surface0)));
    k.push_back(spacer(c::surface0));
    k.push_back(span(std::string(hint), ink(c::overlay1, c::surface0)));
    return cell_box(list_w, c::surface0, std::move(k));
}

}  // namespace

Canvas panel(const PanelView& v, int width, int height) {
    acc = v.accent;
    acc2 = v.accent2;
    static const proto::Windows empty;
    const proto::Windows& ws = v.windows ? *v.windows : empty;
    const std::vector<Item> items = panel_items(ws);
    const int n = static_cast<int>(items.size());
    int ntabs = 0;
    for (const auto& w : ws.list) ntabs += static_cast<int>(w.tabs.size());
    const auto hov = [&](Target t) { return v.hover == t; };
    const int W = width, H = height;
    const int inner_w = W - 2;
    const int rows = panel_list_rows(H);
    const bool with_preview = inner_w >= 88;
    const int list_w = with_preview ? inner_w * 56 / 100 : inner_w;

    // ── body
    Element body;
    if (v.mode == PanelMode::keys) {
        body = keys_view(v, inner_w, rows);
    } else if (v.mode == PanelMode::settings) {
        // One row per setting: its name, its choices as chips (click to
        // pick, applied and saved at once), and what it does underneath
        // the selected row.
        static const std::vector<SettingRow> none;
        const auto& rs = v.settings ? *v.settings : none;
        std::vector<Element> lines;
        const int label_w = 20;
        for (int i = v.scroll; i < static_cast<int>(rs.size()) && static_cast<int>(lines.size()) < rows; ++i) {
            const auto& r = rs[static_cast<std::size_t>(i)];
            const bool sel = i == v.selected;
            const bool hv = hov(Target{Hit::setting, i});
            const std::uint32_t rb = sel ? c::surface0 : hv ? c::mantle : c::base;
            std::vector<Element> k;
            k.push_back(span(sel ? "▌" : " ", ink(acc, rb)));
            k.push_back(cell_box(label_w, rb, {span(" " + r.label, ink(sel ? c::text : c::subtext1, rb, sel))}));
            for (int ci = 0; ci < static_cast<int>(r.choices.size()); ++ci) {
                const Target t{Hit::setting_choice, i * 64 + ci};
                const bool on = ci == r.picked, h = hov(t);
                if (!r.swatches.empty()) {
                    // colours: a swatch, ringed when chosen
                    const std::uint32_t sw = r.swatches[static_cast<std::size_t>(ci)];
                    k.push_back(span(on ? "[" : " ", ink(c::text, rb, true), t));
                    k.push_back(span(" ● ", ink(sw, h ? c::surface1 : rb, true), t));
                    k.push_back(span(on ? "]" : " ", ink(c::text, rb, true), t));
                    continue;
                }
                k.push_back(span(" " + r.choices[static_cast<std::size_t>(ci)] + " ",
                                 ink(on ? c::crust : h ? c::text : c::subtext0, on ? acc : h ? c::surface1 : c::surface0, on), t));
                k.push_back(span(" ", ink(c::text, rb)));
            }
            if (!r.swatches.empty()) k.push_back(span("  " + r.choices[static_cast<std::size_t>(r.picked)], ink(c::overlay1, rb)));
            k.push_back(spacer(rb));
            lines.push_back(cell_box(inner_w, rb, std::move(k), Target{Hit::setting, i}));
            if (sel && static_cast<int>(lines.size()) < rows)
                lines.push_back(cell_box(inner_w, c::base, {span(std::string(static_cast<std::size_t>(label_w + 1), ' ') +
                                                                     fit(r.help, inner_w - label_w - 2),
                                                                 ink(c::overlay1, c::base).with_italic())}));
        }
        while (static_cast<int>(lines.size()) < rows - 1) lines.push_back(cell_box(inner_w, c::base, {}));
        // (the panel's last list row: where the file lives)
        if (static_cast<int>(lines.size()) < rows)
            lines.push_back(cell_box(inner_w, c::base, {span(" saved to " + std::string(v.settings_path), ink(c::surface2, c::base))}));
        body = vstack().grow(1).bg(col(c::base))(std::move(lines));
    } else {
        const int name_w = std::clamp(list_w / 4, 8, 22), act_w = std::clamp(list_w / 7, 6, 12), age_w = 4;

        std::vector<Element> lrows;
        for (int r = 0; r < rows; ++r) {
            const int i = v.scroll + r;
            if (i > n) {
                lrows.push_back(cell_box(list_w, c::base, {}));
                continue;
            }
            const bool sel = i == v.selected;
            std::vector<Element> k;
            if (i == n) {  // "＋ New window" (or its name field)
                const Target t{Hit::new_row, -1};
                if (v.mode == PanelMode::input_new) {
                    lrows.push_back(input_row(list_w, "＋", c::green, v.input, "name it, or just ↵   esc cancel "));
                } else {
                    const std::uint32_t rb = sel ? c::surface0 : hov(t) ? c::mantle : c::base;
                    k.push_back(span(sel ? "▌" : " ", ink(acc, rb)));
                    k.push_back(span(" ＋ ", ink(c::green, rb, true)));
                    k.push_back(span("New window", ink(sel || hov(t) ? c::text : c::subtext0, rb)));
                    k.push_back(spacer(rb));
                    lrows.push_back(cell_box(list_w, rb, std::move(k), t));
                }
                continue;
            }
            const Item it = items[static_cast<std::size_t>(i)];
            const auto& w = ws.list[static_cast<std::size_t>(it.window)];
            const bool this_window = w.id == v.current_window;
            const Target t{Hit::row, i};
            const Target rn{Hit::row_rename, i}, cl{Hit::row_close, i};
            const bool hv = hov(t) || hov(rn) || hov(cl);
            const std::uint32_t rb = sel ? c::surface0 : hv ? c::mantle : c::base;
            const bool is_tab = it.tab >= 0;
            const proto::TabInfo* tab = is_tab ? &w.tabs[static_cast<std::size_t>(it.tab)] : nullptr;
            const std::string what = is_tab ? "tab " + tab->label : "window " + w.name;
            const int indent = is_tab ? 3 : 0;

            if (v.mode == PanelMode::confirm_close && v.target == i) {
                const Target yes{Hit::confirm_yes, i}, no{Hit::confirm_no, i};
                k.push_back(span("▌", ink(c::red, c::surface0)));
                k.push_back(span(std::string(static_cast<std::size_t>(indent), ' ') + " Close ", ink(c::red, c::surface0, true)));
                k.push_back(span(fit(what, name_w + 8), ink(c::text, c::surface0, true)));
                if (!is_tab && w.tabs.size() > 1)
                    k.push_back(span(" and its " + std::to_string(w.tabs.size()) + " tabs", ink(c::subtext0, c::surface0)));
                k.push_back(span("?  ", ink(c::red, c::surface0, true)));
                k.push_back(button("Close", c::red, yes, hov(yes)));
                k.push_back(span(" ", ink(c::text, c::surface0)));
                k.push_back(button("Keep", c::text, no, hov(no)));
                k.push_back(spacer(c::surface0));
                lrows.push_back(cell_box(list_w, c::surface0, std::move(k)));
                continue;
            }
            if (v.mode == PanelMode::input_rename && v.target == i) {
                lrows.push_back(input_row(list_w, "✎", c::blue, v.input, is_tab ? "empty: automatic   ↵ esc " : "↵ save  esc cancel ", indent));
                continue;
            }

            const bool tools = sel || hv;
            const int tools_w = 7;  // always reserved: hovering doesn't shift the columns
            k.push_back(span(sel ? "▌" : " ", ink(acc, rb)));
            if (!is_tab) {
                // a window: ▣ when it's this terminal's, ▢ otherwise
                const bool shown = w.clients > 0;
                k.push_back(span(" ", ink(c::text, rb)));
                k.push_back(span(this_window ? "▣" : "▢", ink(this_window ? c::green : shown ? c::teal : c::overlay1, rb, true)));
                k.push_back(span(" ", ink(c::text, rb)));
                k.push_back(span(fit(w.name, name_w), ink(this_window ? c::green : c::text, rb, true)));
                std::string info = this_window ? "  · this window" : shown ? "  · open elsewhere" : "";
                info += "  · " + std::to_string(w.tabs.size()) + (w.tabs.size() == 1 ? " tab" : " tabs");
                k.push_back(span(fit(info, std::max(0, list_w - name_w - 6 - tools_w)), ink(c::overlay1, rb)));
                k.push_back(spacer(rb));
            } else {
                const bool last = it.tab + 1 == static_cast<int>(w.tabs.size());
                const bool cur = this_window && tab->id == v.current_tab;
                const std::uint32_t ac = tab->alt_screen ? c::peach : tab->running ? c::yellow : c::overlay1;
                const int cwd_w = std::max(0, list_w - (7 + 3 + name_w + 1 + act_w + 1) - 2 - age_w - 1 - tools_w);
                const std::string age = ago(tab->active_ms, v.now_ms);
                k.push_back(span(last ? "   ╰ " : "   │ ", ink(c::surface2, rb)));
                k.push_back(span(std::to_string(it.tab + 1) + " ", ink(cur ? acc : c::overlay0, rb, true)));
                k.push_back(cell_box(name_w + 1, rb, {span(fit(tab->label, name_w), ink(cur ? c::green : c::text, rb, cur))}));
                k.push_back(cell_box(act_w + 1, rb, {span(fit(tab->bell ? "! bell" : activity(*tab), act_w), ink(tab->bell ? c::yellow : ac, rb))}));
                k.push_back(cell_box(cwd_w + 2, rb, {span(fit(pretty_cwd(tab->cwd), cwd_w), ink(c::blue, rb))}));
                k.push_back(cell_box(age_w, rb, {spacer(rb), span(age, ink(c::overlay0, rb))}));
                k.push_back(spacer(rb));
            }
            if (tools) {
                k.push_back(span(" ✎ ", ink(hov(rn) ? c::crust : c::blue, hov(rn) ? c::blue : rb, true), rn));
                k.push_back(span(" ✕ ", ink(hov(cl) ? c::crust : c::red, hov(cl) ? c::red : rb, true), cl));
            } else {
                k.push_back(span("      ", ink(c::text, rb)));
            }
            lrows.push_back(cell_box(list_w, rb, std::move(k), t));
        }
        Element list_col = (vstack().width(m::Dimension::fixed(list_w)).bg(col(c::base))(std::move(lrows)) |
                            m::dsl::hit(hid(Target{Hit::list, -1})))
                               .build();

        if (!with_preview) {
            body = hstack().grow(1).bg(col(c::base))(std::move(list_col));
        } else {
            const int pw = inner_w - list_w - 3;
            const int show = v.hover.hit == Hit::row || v.hover.hit == Hit::row_rename || v.hover.hit == Hit::row_close
                                 ? v.hover.index
                                 : v.selected;
            std::vector<Element> pv;
            if (show >= 0 && show < n) {
                const Item it = items[static_cast<std::size_t>(show)];
                const auto& w = ws.list[static_cast<std::size_t>(it.window)];
                // a window previews the tab it shows
                const proto::TabInfo* s = nullptr;
                if (it.tab >= 0) s = &w.tabs[static_cast<std::size_t>(it.tab)];
                else
                    for (const auto& t : w.tabs)
                        if (t.id == w.active) s = &t;
                if (!s && !w.tabs.empty()) s = &w.tabs.front();
                std::vector<Element> head;
                const std::string name = it.tab >= 0 ? s->label : w.name + " › " + (s ? s->label : "");
                head.push_back(span(fit(name, pw / 2 + 6), ink(c::lavender, c::base, true)));
                if (s && !s->title.empty())
                    head.push_back(span(" · " + fit(s->title, std::max(0, pw - text_width(fit(name, pw / 2 + 6)) - 3)), ink(c::overlay1, c::base)));
                head.push_back(spacer(c::base));
                pv.push_back(hstack().bg(col(c::base))(std::move(head)));
                if (s) {
                    const int lines = rows - 1;
                    const int from = std::max(0, static_cast<int>(s->preview.size()) - lines);
                    for (int k2 = from; k2 < static_cast<int>(s->preview.size()); ++k2)
                        pv.push_back(span(fit(s->preview[static_cast<std::size_t>(k2)], pw), ink(c::subtext0, c::base)));
                    if (s->preview.empty()) pv.push_back(span("(nothing on screen yet)", ink(c::overlay0, c::base)));
                }
            } else {
                pv.push_back(span("a new window", ink(c::text, c::base, true)));
                pv.push_back(span("with one tab, in the current directory", ink(c::overlay1, c::base)));
                pv.push_back(span("it keeps running in the background;", ink(c::overlay0, c::base)));
                pv.push_back(span("open it here or with `zero <name>`", ink(c::overlay0, c::base)));
            }
            Element preview = vstack()
                                  .grow(1)
                                  .bg(col(c::base))
                                  .border(m::BorderStyle::Single, col(c::surface0))
                                  .border_sides(m::BorderSides{false, false, false, true})
                                  .padding(0, 0, 0, 1)(std::move(pv));
            body = hstack().grow(1).bg(col(c::base))(std::move(list_col), std::move(preview));
        }
    }

    // ── footer: buttons on the left, hints on the right
    std::vector<Element> foot;
    {
        struct B {
            std::string label;
            Hit h;
            std::uint32_t accent;
        };
        const B buttons[] = {{"＋ Tab", Hit::btn_new, c::green},
                             {"＋ Window", Hit::btn_window, c::teal},
                             {"✎ Rename", Hit::btn_rename, c::blue},
                             {"⏏ Detach", Hit::btn_detach, c::peach},
                             {v.mode == PanelMode::keys ? "☰ Windows" : "⌨ Keys", Hit::btn_keys, c::lavender},
                             {v.mode == PanelMode::settings ? "☰ Windows" : "⚙ Settings", Hit::btn_settings, c::yellow}};
        int used = 0;
        for (const auto& b : buttons) {
            const Target t{b.h, -1};
            foot.push_back(button(b.label, b.accent, t, hov(t)));
            foot.push_back(span(" ", ink(c::text, c::base)));
            used += text_width(b.label) + 3;
        }
        foot.push_back(spacer(c::base));
        const std::string hint = v.mode == PanelMode::keys       ? "esc back "
                                 : v.mode == PanelMode::settings ? "↑↓ ←→ change  esc back "
                                                                 : "↑↓ move  ↵ open  esc close ";
        if (used + text_width(hint) + 2 < inner_w) foot.push_back(span(hint, ink(c::overlay0, c::base)));
    }

    const Element root = vstack()
                             .width(m::Dimension::fixed(W))
                             .height(m::Dimension::fixed(H))
                             .bg(col(c::base))
                             .border(m::BorderStyle::Round, col(c::surface2))(
                                 std::move(body), hstack().bg(col(c::base))(std::move(foot)));
    Canvas cv = raster(root, W, H, c::text, c::base);

    // ── title and the close button, set into the top border
    int tx = cv.text(2, 0, " ⚡ zero ", Style{c::crust, acc, true});
    cv.tint_bg(2, 0, tx - 2, acc, acc2);
    tx = cv.text(tx, 0,
                 v.mode == PanelMode::keys       ? " keys & mouse "
                 : v.mode == PanelMode::settings ? " settings "
                                                 : " windows ",
                 Style{c::subtext1, c::base, true});
    {
        const int nw = static_cast<int>(ws.list.size());
        const std::string info = " " + std::to_string(nw) + (nw == 1 ? " window" : " windows") + " · " +
                                 std::to_string(ntabs) + (ntabs == 1 ? " tab " : " tabs ");
        const Target close{Hit::btn_close, -1};
        const int cw = 5;
        cv.text(W - 2 - cw - text_width(info), 0, info, Style{c::overlay1, c::base});
        cv.text(W - 2 - cw, 0, "  ✕  ", Style{hov(close) ? c::crust : c::overlay1, hov(close) ? c::red : c::base, true}, close);
    }
    // scroll hints on the list's right edge
    if (v.mode != PanelMode::keys && v.mode != PanelMode::settings) {
        if (v.scroll > 0) cv.text(list_w - 1, 1, "▲", Style{c::overlay0, c::base});
        if (v.scroll + rows < n + 1) cv.text(list_w - 1, rows, "▼", Style{c::overlay0, c::base});
    }
    return cv;
}

}  // namespace zero::ui
