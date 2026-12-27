// zero's views, laid out with maya: the inline tab bar and the drop-down
// panel. maya does the layout (flexbox rows and columns, rounded card,
// chips) and records where every clickable box landed (`| hit(id)`); the
// result is rasterized into a ui::Canvas -- cells plus a hit map -- which
// zero places at whatever terminal row the bar currently sits on.
//
// In zero's own palette, Catppuccin Mocha, with the accent you pick.
//
// What the view files share (private to src/ui): the palette, the accent,
// the small text and element helpers, and the few painters one file draws
// with and another defines. The views are split by what they draw --
// bar.cpp, panel.cpp (the menu and its live preview), panel_pages.cpp
// (keys, settings), history.cpp (fullscreen history, a tab's screen
// as it is) -- so a change to one rebuilds a quarter of them.

#pragma once

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#include <unordered_set>

#include <maya/maya.hpp>
#include <maya/render/renderer.hpp>

#include "zero/client/keys.hpp"
#include "zero/core/frame_key.hpp"
#include "zero/core/paths.hpp"
#include "zero/core/shells.hpp"
#include "zero/ui/inline.hpp"
#include "zero/ui/theme.hpp"

namespace zero::ui {

// (A named namespace, not an anonymous one: the views share it across files.
// Each view file says `using namespace detail;`, which is what an anonymous
// namespace did implicitly -- lookup is unchanged.)
namespace detail {

namespace m = ::maya;
using m::Element;
using m::dsl::hstack;
using m::dsl::vstack;

// ── palette ───────────────────────────────────────────────────────────────
// zero's colours (theme.hpp), by Catppuccin's names: each is a
// reference into the palette in use.
namespace c {
inline const std::uint32_t &crust = pal().crust, &mantle = pal().mantle, &base = pal().base, &surface0 = pal().surface0,
                    &surface1 = pal().surface1, &surface2 = pal().surface2, &overlay0 = pal().overlay0,
                    &overlay1 = pal().overlay1, &subtext0 = pal().subtext0, &subtext1 = pal().subtext1, &text = pal().text,
                    &mauve = pal().mauve, &lavender = pal().lavender, &blue = pal().blue, &sapphire = pal().sapphire,
                    &teal = pal().teal, &green = pal().green, &yellow = pal().yellow, &peach = pal().peach,
                    &red = pal().red, &pink = pal().pink;
}  // namespace c

// The accent (a setting): set at the top of bar() / panel() /
// history_frame(), before anything reads it. Its first value is a constant
// on purpose: an inline thread_local with a dynamic initializer (c::mauve
// reads the palette) makes MinGW emit a TLS init function in every view
// file, and the Windows link fails on the duplicates.
inline thread_local std::uint32_t acc = 0, acc2 = 0;

inline m::Color col(std::uint32_t rgb) {
    return m::Color::rgb(static_cast<std::uint8_t>(rgb >> 16), static_cast<std::uint8_t>(rgb >> 8),
                         static_cast<std::uint8_t>(rgb));
}

inline m::Style ink(std::uint32_t fg, std::uint32_t bg, bool bold = false) {
    return m::Style{}.with_fg(col(fg)).with_bg(col(bg)).with_bold(bold);
}

inline m::HitId hid(Target t) {
    return t.hit == Hit::none ? 0 : m::hit_id(static_cast<std::uint32_t>(t.hit), static_cast<std::uint32_t>(t.index));
}

inline Target target_of(m::HitId id) {
    return {static_cast<Hit>(m::hit_kind(id)), static_cast<int>(static_cast<std::int32_t>(m::hit_index(id)))};
}

/// One run of text in one style, optionally a click target.
inline Element span(std::string s, m::Style st, Target t = {}) {
    Element e = m::dsl::text(for_layout(s), st, m::TextWrap::NoWrap).build();
    if (t.hit == Hit::none) return e;
    return (std::move(e) | m::dsl::hit(hid(t))).build();
}

/// A box of exactly `w` columns holding `kids`, on `bg`.
inline Element cell_box(int w, std::uint32_t bg, std::vector<Element> kids, Target t = {}) {
    Element e = hstack().width(m::Dimension::fixed(std::max(w, 0))).bg(col(bg))(std::move(kids));
    if (t.hit == Hit::none) return e;
    return (std::move(e) | m::dsl::hit(hid(t))).build();
}

inline Element spacer(std::uint32_t bg) { return hstack().grow(1).bg(col(bg))(); }

inline std::uint32_t rgb_of(const std::optional<m::Color>& c, std::uint32_t dflt) {
    if (!c) return dflt;
    const auto lit = m::theme::native.resolve(*c).to_rgb();
    return (static_cast<std::uint32_t>(lit.r()) << 16) | (static_cast<std::uint32_t>(lit.g()) << 8) | lit.b();
}

/// Lay `root` out at w x h and rasterize it, with maya's hit regions as
/// the canvas's hit map.
inline Canvas raster(const Element& root, int w, int h, std::uint32_t fg0, std::uint32_t bg0) {
    Canvas cv(w, h, Style{fg0, bg0});
    if (w <= 0 || h <= 0) return cv;
    m::StylePool pool;
    m::Canvas mc{w, h, &pool};
    mc.keep_marks(true);  // an accent stays on its letter (read back below)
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
            char32_t base;
            std::string_view joined;
            if (cluster_of(cp, base, joined)) {  // (a cluster, drawn whole: for_layout put it in as one wide character)
                cv.put_glyph(x, y, base, 2, joined, s);
                continue;
            }
            cv.put(x, y, cp, cell.width == 1 ? 2 : 1, s);
            if (const auto marks = mc.marks_at(x, y); !marks.empty()) cv.mark(x, y, marks);
        }
    }
    for (const auto& r : m::detail::hit_regions()) cv.hit_rect(r.x, r.y, r.w, r.h, target_of(r.id));
    return cv;
}

// ── text helpers ──────────────────────────────────────────────────────────

/// Cut `s` to `w` cells with an ellipsis.
inline std::string fit(std::string_view s, int w) {
    if (w <= 0) return {};
    if (text_width(s) <= w) return std::string(s);
    std::string out;
    int used = 0;
    for (std::size_t i = 0; i < s.size();) {
        const Unit u = next_unit(s, i);  // (a cluster is cut whole or not at all)
        const std::size_t n = u.len;
        const int cw = u.width;
        if (used + cw > w - 1) break;
        out.append(s.substr(i, n));
        used += cw;
        i += n;
    }
    return out + "…";
}

inline std::string rule(int w) {
    std::string r;
    for (int i = 0; i < w; ++i) r += "─";
    return r;
}

inline std::string pad(std::string s, int w) {
    const int tw = text_width(s);
    if (tw < w) s.append(static_cast<std::size_t>(w - tw), ' ');
    return s;
}

inline std::string pretty_cwd(std::string cwd) {
    if (cwd.starts_with("file://")) {
        const auto slash = cwd.find('/', 7);
        cwd = slash == cwd.npos ? std::string{} : cwd.substr(slash);
    }
    return paths::tilde(std::move(cwd));  // (home as written, or its real path: ~ either way)
}

inline std::string ago(std::int64_t then, std::int64_t now) {
    if (then <= 0 || now <= then) return "now";
    const auto s = (now - then) / 1000;
    if (s < 10) return "now";
    if (s < 60) return std::to_string(s) + "s";
    if (s < 3600) return std::to_string(s / 60) + "m";
    if (s < 86400) return std::to_string(s / 3600) + "h";
    return std::to_string(s / 86400) + "d";
}

/// When it started, for a row that has room: "new 2h". Empty while it's
/// young (under a minute) -- next to "now" it only repeated it.
inline std::string created_label(std::int64_t created_ms, std::int64_t now_ms) {
    if (created_ms <= 0 || now_ms - created_ms < 60'000) return {};
    return "new " + ago(created_ms, now_ms);
}

/// A row without room for both: how old, alone ("2h"); never "newno".
inline std::string compact_created(std::int64_t created_ms, std::int64_t now_ms) {
    return created_ms > 0 ? ago(created_ms, now_ms) : std::string{};
}

inline bool is_shell(std::string_view p) { return is_shell_name(p); }

/// "4s", "2m10s", "1h05": how long a command ran.
inline std::string took(std::int64_t ms) {
    const auto s = std::max<std::int64_t>(0, ms / 1000);
    if (s < 60) return std::to_string(s) + "s";
    if (s < 3600) return std::to_string(s / 60) + "m" + (s % 60 ? std::to_string(s % 60) + "s" : "");
    const auto m = s / 60 % 60;
    return std::to_string(s / 3600) + "h" + (m < 10 ? "0" : "") + std::to_string(m);
}

/// A tab's state in a glyph, a few words and a colour: what runs, or the
/// last command and how it went.  ◌ cargo build · ✓ make · ✗ pytest
struct Status {
    std::string glyph, text;
    std::uint32_t fg;
};
inline Status status_of(const proto::TabInfo& t) {
    if (t.bell) return {"!", "bell", c::yellow};
    if (t.alt_screen) return {"▣", t.program.empty() ? "full screen" : t.program, c::peach};
    if (!t.command.empty()) {
        if (t.running) return {"◌", t.command, c::yellow};
        if (t.exit == 0) return {"✓", t.command, c::green};
        if (t.exit > 0) return {"✗", t.command, c::red};
    }
    if (t.done == 2) return {"✗", "failed", c::red};
    if (t.done == 1) return {"✓", "done", c::green};
    if (!is_shell(t.program)) return {"◌", t.program, c::yellow};
    return {"›", t.running ? "running" : "shell", c::overlay1};
}

/// The status as it reads beside the tab's own name: a tab named after what
/// runs in it ("sleep") says how it's going, not the name again.
inline Status status_beside(const proto::TabInfo& t) {
    Status s = status_of(t);
    if (s.text != t.label) return s;
    if (s.glyph == "◌") s.text = "running";
    else if (s.glyph == "✓") s.text = "done";
    else if (s.glyph == "✗") s.text = "failed";
    else if (s.glyph == "▣") s.text = "full screen";
    return s;
}

enum class PillAlign { left, center, right };
struct PillSegment { std::string text; Style style; int drop = -1; bool accent = false; };

inline void tab_pill(Canvas& cv, int x0, int y, int width, const proto::WindowInfo& window, const proto::TabInfo& tab,
              std::int64_t now_ms, int position = 0, int total = 0, std::string_view hint = {},
              PillAlign align = PillAlign::left) {
    if (width <= 0 || y < 0 || y >= cv.height()) return;
    std::string count;
    if (total > 1 && position > 0) count = " " + std::to_string(position) + "/" + std::to_string(total);
    std::vector<PillSegment> parts{
        {" ⚡" + count + " ", Style{c::crust, acc, true}, -1, true},
        {" " + fit(window.name, 18) + " › ", Style{c::subtext0, c::surface0}},
        {fit(tab.label, 24) + " ", Style{c::text, c::surface0, true}},
    };
    // where it is (unless its name already says it), and the terminal title a
    // program set -- not a shell's own "user@host:~/dir", which only says it again
    if (const std::string cwd = pretty_cwd(tab.cwd); !cwd.empty() && cwd != tab.label)
        parts.push_back({" " + fit_path(cwd, 28) + " ", Style{c::blue, c::surface0}, 3});
    if (!tab.title.empty() && tab.title != tab.label && tab.title.find('@') == std::string::npos &&
        tab.title.find(pretty_cwd(tab.cwd)) == std::string::npos)
        parts.push_back({" " + fit(tab.title, 24) + " ", Style{c::subtext1, c::surface0}, 3});
    const Status status = status_of(tab);
    if (status.glyph != "›") {
        std::string text = " " + status.glyph + " " + fit(status.text, 20);
        if (tab.running && tab.started_ms > 0 && now_ms > tab.started_ms) text += " " + took(now_ms - tab.started_ms);
        parts.push_back({text + " ", Style{status.fg, c::mantle}, 2});
    }
    if (now_ms - tab.active_ms < 2000) parts.push_back({" ● live ", Style{c::green, c::mantle}, 1});
    if (!hint.empty()) parts.push_back({" " + std::string(hint) + " ", Style{c::text, c::surface1}, 4});

    const int room = std::max(0, width - 2);
    const auto used = [&] {
        int n = 0;
        for (const auto& p : parts) n += text_width(p.text);
        return n;
    };
    while (used() > room) {
        int remove = -1;
        for (int rank = 4; rank >= 0 && remove < 0; --rank)
            for (std::size_t i = parts.size(); i-- > 0;)
                if (parts[i].drop == rank) { remove = static_cast<int>(i); break; }
        if (remove < 0) break;
        parts.erase(parts.begin() + remove);
    }
    if (used() > room) {
        const int brand = text_width(parts.front().text);
        const int identity = std::max(0, room - brand);
        if (identity < 5) {
            parts.resize(1);
            parts.front().text = fit(parts.front().text, room);
        } else {
            const int name_w = std::min(18, (identity - 5) / 2);
            const int label_w = std::max(0, identity - name_w - 5);
            parts[1].text = " " + fit(window.name, name_w) + " › ";
            parts[2].text = fit(tab.label, label_w) + " ";
            parts.front().text = fit(parts.front().text, room - text_width(parts[1].text) - text_width(parts[2].text));
        }
    }
    const int width_used = std::min(used(), room);
    int x = align == PillAlign::left ? x0 + 1
          : align == PillAlign::right ? x0 + width - width_used - 1
                                      : x0 + (width - width_used) / 2;
    const int start = x;
    for (const auto& p : parts) {
        const int before = x;
        x = cv.text(x, y, p.text, p.style, {}, x0 + width - 1);
        if (p.accent && x > before) cv.tint_bg(before, y, x - before, acc, acc2);
    }
    if (y + 1 < cv.height()) cv.shade(start + 1, y + 1, std::min(width_used, x0 + width - start - 1), 1, c::crust, 0.4f);
}

/// A choice in a question ("Close api?"): its key on a keycap, then what it
/// does -- `↵ Close`, `esc Cancel` -- so which key does what is never a
/// puzzle. `danger`: the one that ends something, filled red; it's the default
/// (↵). Under the pointer, each lights up; a click does the same as its key.
inline Element choice(std::string_view key, std::string_view label, bool danger, Target t, bool hovered) {
    const std::uint32_t bg = danger ? (hovered ? mix(c::red, c::text, 0.25f) : c::red) : (hovered ? c::surface2 : c::surface1);
    const std::uint32_t fg = danger ? c::crust : c::text;
    const std::uint32_t cap = danger ? mix(c::red, c::crust, 0.45f) : c::surface0;
    std::vector<Element> kids;
    kids.push_back(span(" " + std::string(key) + " ", ink(danger ? c::text : c::subtext1, cap, true)));
    kids.push_back(span(" " + std::string(label) + " ", ink(fg, bg, true)));
    Element e = hstack().bg(col(bg))(std::move(kids));
    return (std::move(e) | m::dsl::hit(hid(t))).build();
}

inline std::string prefix_label(char prefix) { return std::string("⌃") + (prefix >= 'a' && prefix <= 'z' ? static_cast<char>(prefix - 32) : prefix); }

inline std::string folder_label(const proto::TabInfo& tab) {
    if (tab.cwd.empty()) return tab.label;
    if (paths::is_home(tab.cwd)) return "~";
    const std::string_view path = paths::trim_seps(tab.cwd);
    const auto sep = paths::last_sep(path);
    const std::string_view leaf = sep == std::string::npos ? std::string_view(path) : std::string_view(path).substr(sep + 1);
    return leaf.empty() ? tab.label : std::string(leaf);
}

inline std::vector<std::string> tab_pill_labels(const proto::WindowInfo* window, std::string_view mode, bool by_program = false) {
    if (!window) return {};
    const auto& tabs = window->tabs;
    std::vector<std::string> labels(tabs.size());
    std::vector<bool> folder(tabs.size(), false);
    const auto use_folder = [&](std::size_t i) {
        folder[i] = !tabs[i].cwd.empty();
        labels[i] = folder_label(tabs[i]);
    };
    for (std::size_t i = 0; i < tabs.size(); ++i) {
        const auto& tab = tabs[i];
        if (!tab.name.empty()) labels[i] = tab.name;
        else if (mode == "folder") use_folder(i);
        else if (mode == "program" && !tab.program.empty()) labels[i] = tab.program;
        else if (mode == "title" && !tab.title.empty()) labels[i] = tab.title;
        else if (mode == "title" && !tab.program.empty()) labels[i] = tab.program;
        else use_folder(i);
    }

    // Folder names can collide across different directories. Add just enough
    // parent folders to keep those pills distinct, as the server does by default.
    std::vector<std::vector<std::string>> parts(tabs.size());
    for (std::size_t i = 0; i < tabs.size(); ++i) {
        if (!folder[i]) continue;
        std::string_view path = paths::trim_seps(tabs[i].cwd);
        while (!path.empty()) {
            const auto sep = paths::last_sep(path);
            parts[i].emplace_back(sep == path.npos ? path : path.substr(sep + 1));
            if (sep == path.npos) break;
            path = paths::trim_seps(path.substr(0, sep));
        }
    }
    std::unordered_map<std::string, std::vector<std::size_t>> groups;
    for (std::size_t i = 0; i < tabs.size(); ++i)
        if (folder[i]) groups[labels[i]].push_back(i);
    for (const auto& [_, group] : groups) {
        if (group.size() < 2) continue;
        std::unordered_set<std::string_view> directories;
        for (const auto i : group) directories.insert(tabs[i].cwd);
        if (directories.size() < 2) continue;
        for (std::size_t depth = 2; depth <= 4; ++depth) {
            std::vector<std::string> candidates;
            std::unordered_map<std::string, std::string_view> seen;
            bool clash = false;
            for (const auto i : group) {
                std::string label;
                const auto count = std::min(depth, parts[i].size());
                for (std::size_t k = count; k > 0; --k) {
                    if (!label.empty()) label += '/';
                    label += parts[i][k - 1];
                }
                const auto [it, inserted] = seen.emplace(label, tabs[i].cwd);
                if (!inserted && it->second != tabs[i].cwd) clash = true;
                candidates.push_back(std::move(label));
            }
            if (!clash || depth == 4) {
                for (std::size_t k = 0; k < group.size(); ++k) labels[group[k]] = std::move(candidates[k]);
                break;
            }
        }
    }
    // Tabs in the very same folder: what runs in each tells them apart
    // ("web · npm", "web · vim"); idle shells keep the folder's name alone.
    // (The bar's only: the map and find show what runs in a column of their own.)
    if (by_program) {
        std::unordered_map<std::string, std::vector<std::size_t>> same;
        for (std::size_t i = 0; i < tabs.size(); ++i)
            if (folder[i]) same[labels[i]].push_back(i);
        for (const auto& [_, group] : same) {
            if (group.size() < 2) continue;
            for (const auto i : group) {
                const auto& t = tabs[i];
                std::string what;
                if (!is_shell(t.program)) what = t.program;
                else if (t.running && !t.command.empty()) what = t.command.substr(0, t.command.find(' '));
                if (!what.empty()) labels[i] += " · " + fit(what, 12);
            }
        }
    }
    return labels;
}

// ── shared between the view files (each defined where it's drawn) ──────────

// panel_pages.cpp: the menu's buttons, and its keys / settings pages
Element foot_button(const std::string& label, Target t, bool hovered);
Element button(std::string label, std::uint32_t accent, Target t, bool hovered);
/// How the keys screen lays out at this size: the logo big (a pixel a block,
/// 7 rows), small (half blocks, 4 rows) or not at all, and the key columns.
struct KeysPlan {
    int logo = 0;   // 2 big, 1 small, 0 none
    int top = 0;    // rows above the keys: the logo, the tagline, air
    int ncols = 1;
};
KeysPlan keys_plan(int inner_w, int rows);
void paint_logo(Canvas& cv, int x0, int w, int y0, int size, std::uint32_t a1, std::uint32_t a2);
Element keys_view(const PanelView& v, int inner_w, int rows);
Element settings_view(const PanelView& v, int inner_w, int rows);

// panel.cpp: the menu's live preview
std::uint32_t blend(std::uint32_t a, std::uint32_t b, float t);
std::size_t next_cp(std::string_view s, std::size_t i, char32_t& cp);
extern Target g_hover;                          // ...and what's under the mouse
void paint_preview(Canvas& cv, const PanelLayout& L, const proto::Windows& ws, const std::vector<Item>& items, int show,
                   std::int64_t now_ms);

// history.cpp: a tab's screen as it is
void paint_screen(Canvas& cv, const proto::ScreenShot& shot, int W, int H);
// panel.cpp: a window's tabs as cards
void tab_grid(Canvas& cv, const proto::WindowInfo& w, const std::vector<int>& item_of, int x0, int y0, int W, int H,
              const Target& hover, std::int64_t now_ms, bool own, std::uint32_t own_tab, const proto::ScreenShot* here,
              int focus_item = -1);

}  // namespace detail

}  // namespace zero::ui

