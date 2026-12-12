// zero's views, laid out with maya: the inline tab bar and the drop-down
// panel. maya does the layout (flexbox rows and columns, rounded card,
// chips) and records where every clickable box landed (`| hit(id)`); the
// result is rasterized into a ui::Canvas -- cells plus a hit map -- which
// zero places at whatever terminal row the bar currently sits on.
//
// In the theme you pick (◆ Settings → Theme); Catppuccin Mocha by default.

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
#include "zero/ui/inline.hpp"
#include "zero/ui/theme.hpp"

namespace zero::ui {

namespace {

namespace m = ::maya;
using m::Element;
using m::dsl::hstack;
using m::dsl::vstack;

// ── palette ───────────────────────────────────────────────────────────────
// The live theme's colours (theme.hpp), by Catppuccin's names: each is a
// reference into the palette in use, so a theme change -- or a frame of the
// cross-fade between two -- is what the next draw paints with.
namespace c {
const std::uint32_t &crust = pal().crust, &mantle = pal().mantle, &base = pal().base, &surface0 = pal().surface0,
                    &surface1 = pal().surface1, &surface2 = pal().surface2, &overlay0 = pal().overlay0,
                    &overlay1 = pal().overlay1, &subtext0 = pal().subtext0, &subtext1 = pal().subtext1, &text = pal().text,
                    &mauve = pal().mauve, &lavender = pal().lavender, &blue = pal().blue, &sapphire = pal().sapphire,
                    &teal = pal().teal, &green = pal().green, &yellow = pal().yellow, &peach = pal().peach,
                    &red = pal().red, &pink = pal().pink;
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

std::string rule(int w) {
    std::string r;
    for (int i = 0; i < w; ++i) r += "─";
    return r;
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

std::string created_label(std::int64_t created_ms, std::int64_t now_ms) {
    return "new " + (created_ms > 0 ? ago(created_ms, now_ms) : "?");
}

std::string compact_created(std::int64_t created_ms, std::int64_t now_ms) {
    return "new" + (created_ms > 0 ? ago(created_ms, now_ms) : "?");
}

bool is_shell(std::string_view p) {
    static constexpr std::string_view shells[] = {"bash", "zsh", "fish", "sh", "dash", "nu", "elvish", "xonsh", "ksh", "tcsh"};
    return p.empty() || std::ranges::find(shells, p) != std::end(shells);
}

/// "4s", "2m10s", "1h05": how long a command ran.
std::string took(std::int64_t ms) {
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
Status status_of(const proto::TabInfo& t) {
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

enum class PillAlign { left, center, right };
struct PillSegment { std::string text; Style style; int drop = -1; bool accent = false; };

void tab_pill(Canvas& cv, int x0, int y, int width, const proto::WindowInfo& window, const proto::TabInfo& tab,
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
    if (!tab.title.empty() && tab.title != tab.label)
        parts.push_back({" " + fit(tab.title, 24) + " ", Style{c::subtext1, c::surface0}, 3});
    const Status status = status_of(tab);
    if (status.glyph != "›") {
        std::string text = " " + status.glyph + " " + fit(status.text, 20);
        if (tab.running && tab.started_ms > 0 && now_ms > tab.started_ms) text += " " + took(now_ms - tab.started_ms);
        parts.push_back({text + " ", Style{status.fg, c::mantle}, 2});
    }
    if (now_ms - tab.active_ms < 2000) parts.push_back({" ● live ", Style{c::green, c::mantle}, 1});
    parts.push_back({std::to_string(tab.size.cols) + "×" + std::to_string(tab.size.rows) + " ", Style{c::overlay0, c::mantle}, 0});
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

std::string prefix_label(char prefix) { return std::string("⌃") + static_cast<char>(prefix - 32); }

std::string folder_label(const proto::TabInfo& tab) {
    if (tab.cwd.empty()) return tab.label;
    if (paths::is_home(tab.cwd)) return "~";
    const std::string_view path = paths::trim_seps(tab.cwd);
    const auto sep = paths::last_sep(path);
    const std::string_view leaf = sep == std::string::npos ? std::string_view(path) : std::string_view(path).substr(sep + 1);
    return leaf.empty() ? tab.label : std::string(leaf);
}

std::vector<std::string> tab_pill_labels(const proto::WindowInfo* window, std::string_view mode) {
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
    return labels;
}

}  // namespace

// ── the bar ───────────────────────────────────────────────────────────────
//
//  ⚡ zero   1 work •   2 api ·nvim   3 logs !   ＋              ⌃B  menu
//
Canvas bar(const BarView& v, int width) {
    acc = v.accent;
    acc2 = v.accent2;
    const auto hov = [&](Target t) { return v.hover == t; };
    if (v.confirm) {
        // a busy tab closed from the bar: the bar itself asks, and goes back
        // after (the panel keeps its own question for closes made there)
        const proto::TabInfo& t = *v.confirm;
        const Target yes{Hit::bar_close_yes, -1}, no{Hit::bar_close_no, -1}, keep{Hit::bar_close_keep, -1};
        const std::string doing = t.running && !t.command.empty() ? t.command : t.program;
        const bool frame = v.confirm_frame;
        const bool offer_keep = frame || v.confirm_keep;
        std::vector<Element> row;
        row.push_back(span(" ✕ ", ink(c::crust, c::red, true)));
        std::string name;
        if (frame) {
            row.push_back(span(" Close this frame", ink(c::red, c::mantle, true)));
        } else {
            row.push_back(span(" Close ", ink(c::red, c::mantle, true)));
            name = fit(t.label, std::max(8, width / 4));
            row.push_back(span(name, ink(c::text, c::mantle, true)));
        }
        row.push_back(span("?", ink(c::red, c::mantle, true)));
        const std::string a = frame ? " End it " : " Close ";
        const std::string b = " Keep running ";
        const std::string keys = offer_keep ? "  ↵ k esc " : "  ↵ esc ";
        const int tail = text_width(a) + 1 + (offer_keep ? text_width(b) + 1 : 0) + 8 + text_width(keys);
        const int room = width - 3 - (frame ? 17 : 7 + text_width(name)) - 1 - tail - 2;
        std::string why;
        if (!frame && t.panes > 1 && t.ends > 1) why = std::to_string(t.ends) + " shells end";
        else if (!doing.empty() && doing != t.label) why = fit(doing, std::max(4, room - 14)) + " is running";
        else why = "its shell is running";
        if (room > 12) row.push_back(span("  " + fit(why, room - 2), ink(c::subtext0, c::mantle)));
        row.push_back(spacer(c::mantle));
        row.push_back(span(a, ink(hov(yes) ? c::crust : c::red, hov(yes) ? c::red : c::surface0, true), yes));
        row.push_back(span(" ", ink(c::text, c::mantle)));
        if (offer_keep) {
            row.push_back(span(b, ink(hov(keep) ? c::crust : c::green, hov(keep) ? c::green : c::surface0, true), keep));
            row.push_back(span(" ", ink(c::text, c::mantle)));
        }
        row.push_back(span(" Cancel ", ink(hov(no) ? c::crust : c::text, hov(no) ? c::text : c::surface0, true), no));
        row.push_back(span(keys, ink(c::overlay0, c::mantle)));
        const Element root = hstack().width(m::Dimension::fixed(width)).height(m::Dimension::fixed(1)).bg(col(c::mantle))(std::move(row));
        return raster(root, width, 1, c::subtext0, c::mantle);
    }
    if (v.armed && v.picking > 0) {
        // ⌃B w: each frame shows a one-key label; the bar says what to press
        std::vector<Element> row;
        row.push_back(span(" " + prefix_label(v.prefix) + " w ", ink(c::crust, c::peach, true)));
        row.push_back(span("  go to frame  ", ink(c::text, c::mantle, true)));
        for (int k = 1; k <= std::min(v.picking, 9); ++k) {
            row.push_back(span(" " + std::to_string(k) + " ", ink(c::crust, acc, true)));
            row.push_back(span(" ", ink(c::text, c::mantle)));
        }
        if (v.picking > 9) {
            const int last = std::min(v.picking, 35);
            std::string letters(1, static_cast<char>(frame_key::label(10)));
            if (last > 10) letters += "–" + std::string(1, static_cast<char>(frame_key::label(static_cast<std::uint32_t>(last))));
            row.push_back(span(" " + letters + " ", ink(c::crust, acc, true)));
        }
        if (v.picking > 35) row.push_back(span(" arrows ", ink(c::overlay0, c::mantle)));
        row.push_back(spacer(c::mantle));
        row.push_back(span("esc ", ink(c::overlay0, c::mantle)));
        const Element root = hstack().width(m::Dimension::fixed(width)).height(m::Dimension::fixed(1)).bg(col(c::mantle))(std::move(row));
        return raster(root, width, 1, c::subtext0, c::mantle);
    }
    if (v.armed) {
        // ⌃B pressed: the bar becomes the keys, each a clickable chip
        std::vector<Element> row;
        row.push_back(span(" " + prefix_label(v.prefix) + " ", ink(c::crust, c::peach, true)));
        row.push_back(span(" ", ink(c::text, c::mantle)));
        int used = text_width(prefix_label(v.prefix)) + 3;
        int idx = 0;
        for (const auto& b : keys::bindings()) {
            const int action = idx++;  // its place in the enum, whether shown or not
            const char key = b.keys[0];
            std::string what{b.help};
            if (const auto cut = what.find(':'); cut != what.npos) what = what.substr(0, cut);
            if (const auto p = what.find(" ("); p != what.npos) what.resize(p);
            if (what.ends_with(" you were in")) what.resize(what.size() - 12);
            if (what.ends_with(" this tab")) what.resize(what.size() - 9);
            if (what.ends_with(" this frame")) what.resize(what.size() - 11);
            if (what.ends_with(" tab")) what.resize(what.size() - 4);
            if (what.ends_with(" the screen")) what.resize(what.size() - 11);
            if (what == "new") what = "new tab";
            if (what == "redraw" || what == "previous shell") continue;  // (rarely needed / ] has a twin: keep the strip short)
            if (v.split_only_hidden && (what == "zoom" || what == "go to frame")) continue;  // (only when split)
            while (!what.empty() && what.back() == ' ') what.pop_back();
            const Target t{Hit::action, action};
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
    const auto labels = tab_pill_labels(v.window, v.tab_pill);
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
    // Room is spent on the tabs first: secondary status, the clock and the
    // menu word give way before any visible tab loses its name.
    int natural = 0;  // the tabs as they'd like to be, + the window chip, ＋, the prefix chip
    for (std::size_t i = 0; i < labels.size(); ++i)
        natural += 4 + text_width(std::to_string(i + 1)) + std::min(text_width(labels[i]), 24) + 2;
    natural += (v.window ? std::min(text_width(v.window->name), 16) : 4) + 6 + 4 + 5;
    const int share_width = v.other_sized && !v.active
        ? text_width(" ↕ " + std::to_string(v.other_size.cols) + "×" + std::to_string(v.other_size.rows) + " · other terminal ")
        : v.others > 0 && !v.active
            ? text_width(v.others == 1 ? "◫ also open in another terminal " : "◫ also open in " + std::to_string(v.others) + " other terminals ")
            : 0;
    const int hidden_width = v.hidden > 0 && !v.active ? text_width(" ○ " + std::to_string(v.hidden) + " hidden ") : 0;
    const int clock_width = v.clock.empty() ? 0 : text_width("  " + std::string(v.clock) + " ");
    const int scrollback_width = v.lent && !v.active ? text_width(" ⇅ scrollback  ") : 0;
    const int nested_width = v.nested ? text_width(" inner · twice: this menu ") : 0;
    const bool tiny = width < 30;
    const bool tight = tiny || natural + share_width + hidden_width + clock_width + scrollback_width + nested_width +
                       (v.toast.empty() ? 0 : text_width(v.toast) + 4) + 6 > width;
    if (!v.toast.empty() && !tiny) {
        add_right("● ", ink(acc, c::mantle, true));
        const int toast_w = tight ? std::max(8, width / 3) : std::max(8, width / 2);
        add_right(fit(v.toast, toast_w) + "  ", ink(c::subtext1, c::mantle));
    }
    if (v.lent && !v.active && !tight) {
        add_right(" ⇅ scrollback ", ink(c::blue, c::mantle, true));
        add_right(" ", ink(c::text, c::mantle));
    }
    // Two terminals of different sizes on this window: the tab has the
    // other one's size (it's in use there). Say so; a click makes it this one's.
    if (v.other_sized && !v.active && !tiny) {
        const Target fit{Hit::fit, -1};
        const bool h = v.hover == fit;
        const std::string sz = std::to_string(v.other_size.cols) + "×" + std::to_string(v.other_size.rows);
        add_right(tight ? "↕" : h ? " ↕ fit here " : " ↕ " + sz + " · other terminal ", ink(h ? c::crust : c::peach, h ? c::peach : c::mantle, true), fit);
        add_right(" ", ink(c::text, c::mantle));
    } else if (v.others > 0 && !v.active && !tight) {
        add_right(v.others == 1 ? "◫ also open in another terminal " : "◫ also open in " + std::to_string(v.others) + " other terminals ", ink(c::overlay1, c::mantle));
    }
    const Target menu{Hit::logo, -1};
    if (v.hidden > 0 && !v.active && !tiny && !tight) {  // shells running hidden: a click shows the picker
        const Target pick{Hit::action, static_cast<int>(keys::Action::buffers)};
        const bool h = hov(pick);
        add_right(" ○ " + std::to_string(v.hidden) + " hidden ", ink(h ? c::crust : c::overlay1, h ? acc : c::mantle, h), pick);
        add_right(" ", ink(c::text, c::mantle));
    }
    if (v.active) {
        if (!tiny && !tight) {
            add_right("esc", ink(c::subtext1, c::mantle, true));
            add_right(" close ", ink(c::overlay1, c::mantle));
        }
    } else {
        const bool h = hov(menu);
        if (v.nested) {  // the prefix goes to the zero inside; twice is ours
            add_right(tiny ? prefix_label(v.prefix) : " " + prefix_label(v.prefix) + " ", ink(h ? c::crust : c::text, h ? acc : c::surface1, true), menu);
            if (!tight) add_right(" inner · twice: this menu ", ink(h ? c::text : c::overlay1, h ? c::surface0 : c::mantle, h), menu);
        } else {
            add_right(tiny ? prefix_label(v.prefix) : " " + prefix_label(v.prefix) + " ", ink(h ? c::crust : c::text, h ? acc : c::surface1, true), menu);
            // the word for newcomers: on arrival and under the pointer; else
            // the chip alone, and the bar stays quiet
            if ((v.menu_word || h) && !tight) add_right(" menu ", ink(h ? c::text : c::overlay1, h ? c::surface0 : c::mantle, h), menu);
            else add_right(" ", ink(c::text, c::mantle), menu);
        }
    }
    if (!v.clock.empty() && !tight) add_right("  " + std::string(v.clock) + " ", ink(c::overlay0, c::mantle));

    // ── left: the window (⚡ + its name), then its tabs, then ＋
    std::vector<Element> left;
    const Target logo{Hit::logo, -1};
    // tight: the window's name shrinks, then goes (a name of 1-2 letters is noise)
    const int wcap = tight ? width / 12 : 16;
    const std::string wname = !v.window ? std::string("zero")
                                : tight && wcap < 4 ? std::string{}
                                                    : fit(v.window->name, wcap);
    const std::string logo_s = tiny ? "⚡" : wname.empty() ? (v.active ? " ⚡ ✕ " : " ⚡ ")
                               : v.active   ? " ⚡ " + wname + " ✕ " : " ⚡ " + wname + " ▾ ";
    const int logo_w = text_width(logo_s);
    left.push_back(span(logo_s, ink(c::crust, acc, true), logo));
    left.push_back(span(" ", ink(c::text, c::mantle)));

    struct Tab {
        int i;
        std::string num, label, panes, extra;  // label: the full name; panes: " ⊞2"
        std::uint32_t extra_fg;
        int nw = 0;      // columns its name gets now (0: the number alone)
        std::string name;
        int w = 0;
    };
    std::vector<Tab> tabs;
    for (int i = 0; i < n; ++i) {
        const auto& s = list[static_cast<std::size_t>(i)];
        Tab t{i, std::to_string(i + 1), labels[static_cast<std::size_t>(i)],
              s.panes > 1 ? (s.zoomed ? " ▣ 1/" + std::to_string(s.panes) : " ⊞" + std::to_string(s.panes)) : "", "", c::overlay1, 0, {}, 0};
        const bool unseen = v.seen && i != cur &&
                            (!v.seen->contains(s.id) || v.seen->at(s.id) < s.active_ms);
        // output arriving right now in a tab you're not looking at: a spinner
        // that turns as the output does (it's drawn when output comes)
        const bool streaming = i != cur && v.heard && v.heard->contains(s.id) && v.now_ms - v.heard->at(s.id) < kLiveMs;
        static constexpr std::string_view spin[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
        if (s.bell && i != cur) t.extra = " !", t.extra_fg = c::red;
        else if (s.nested) t.extra = " ⇄", t.extra_fg = c::teal;
        else if (s.done == 2 && i != cur) t.extra = " ✗", t.extra_fg = c::red;
        else if (s.done == 1 && i != cur) t.extra = " ✓", t.extra_fg = c::green;
        else if (streaming) t.extra = " " + std::string(spin[(v.now_ms / 120) % 10]), t.extra_fg = c::teal;
        else if (s.running && i != cur) t.extra = " ◌", t.extra_fg = c::yellow;
        else if (unseen) t.extra = " •", t.extra_fg = c::peach;
        t.nw = std::min(text_width(t.label), 24);
        tabs.push_back(std::move(t));
    }
    // dragging: show the tab where it would land; hits are positions then
    const bool dragging = v.drag_from >= 0 && v.drag_from < n && v.drag_to >= 0 && v.drag_to < n;
    if (dragging && v.drag_from != v.drag_to) {
        Tab moved = tabs[static_cast<std::size_t>(v.drag_from)];
        tabs.erase(tabs.begin() + v.drag_from);
        tabs.insert(tabs.begin() + v.drag_to, std::move(moved));
    }
    int cpos = cur;  // where the current tab is now
    for (int k = 0; k < n; ++k)
        if (tabs[static_cast<std::size_t>(k)].i == cur) cpos = k;
    const int add_w = tiny ? text_width("＋") : 4;
    const int room = width - logo_w - 1 - add_w - rw - 1;
    // fit the tabs to the room:
    //   1. every name whole (up to 24 columns)
    //   2. names shorten evenly -- the longest loses a column, again and
    //      again -- to a readable floor (yours to 10, others to 5)
    //   3. if names still don't fit, tabs scroll out of sight around yours;
    //      a visible tab is never reduced to just its number
    //   4. use any spare room to grow the visible names again
    const auto width_of = [](const Tab& t) {
        // " 3 name • " -- or, the number alone, " 3• " / " 3 "
        const int ex = text_width(t.extra);
        return 1 + text_width(t.num) + (t.nw > 0 ? 1 + t.nw + text_width(t.panes) + ex : ex > 0 ? ex - 1 : 0) + 1;
    };
    // (a running total of the tabs' widths: each change adjusts it, so the
    // fitting below is linear in the tabs, never quadratic)
    int sum = 0;
    for (const auto& t : tabs) sum += width_of(t) + 1;
    const auto total = [&] { return sum; };
    const auto set_nw = [&](Tab& t, int nw) {
        sum -= width_of(t);
        t.nw = nw;
        sum += width_of(t);
    };
    const auto floor_of = [&](int j) {
        return std::min(j == cpos ? 10 : 5, text_width(tabs[static_cast<std::size_t>(j)].label));
    };
    if (n > 0) {
        // 2: the longest loses a column, again and again (ties: the first
        // one first) -- level by level, in index order, which is the same
        for (int top = 24; top > 0 && total() > room; --top)
            for (int j = 0; j < n && total() > room; ++j) {
                auto& t = tabs[static_cast<std::size_t>(j)];
                if (t.nw >= top && t.nw > floor_of(j)) set_nw(t, t.nw - 1);
            }
        auto& me = tabs[static_cast<std::size_t>(cpos)];
        // If the terminal is narrower than the current tab itself, shorten
        // only as much as physically required; normal overflow scrolls tabs.
        while (width_of(me) + 1 > room && me.nw > 0) set_nw(me, me.nw - 1);
        // If everything fits, give spare columns back to the names, current
        // first and then outward.
        if (total() <= room) {
            std::vector<int> order{cpos};
            for (int d = 1; d < n; ++d)
                for (const int j : {cpos + d, cpos - d})
                    if (j >= 0 && j < n) order.push_back(j);
            const auto want = [&](int j) { return std::min(text_width(tabs[static_cast<std::size_t>(j)].label), 24); };
            for (bool grew = true; grew;) {
                grew = false;
                for (const int j : order) {
                    if (total() >= room) break;  // (no column to spare: nothing can grow)
                    auto& t = tabs[static_cast<std::size_t>(j)];
                    const int was = t.nw;
                    const int to = t.nw == 0 ? std::min(3, want(j)) : t.nw + 1;
                    if (to == was || to > want(j)) continue;
                    set_nw(t, to);
                    if (total() > room) set_nw(t, was);
                    else grew = true;
                }
            }
        }
    }
    for (auto& t : tabs) {
        t.name = t.nw > 0 ? fit(t.label, t.nw) + t.panes : std::string{};
        t.w = width_of(t);
    }
    // "‹2 " and "3› ": their real widths, while tabs are hidden on that side
    const auto mark_w = [&](int f, int l) {
        return (f > 0 ? 2 + text_width(std::to_string(f)) : 0) + (l < n ? 2 + text_width(std::to_string(n - l)) : 0);
    };
    // the window of tabs shown: grow around the current one
    int first = 0, last = 0;  // [first, last)
    {
        int used = 0;
        first = last = std::clamp(cpos, 0, std::max(n - 1, 0));
        if (n > 0) {  // current tab is always kept in the visible window
            used = tabs[static_cast<std::size_t>(cpos)].w + 1;
            last = cpos + 1;
            for (bool grew = true; grew;) {
                grew = false;
                // (the markers: room for "‹N " and "N› " while anything is hidden)
                const auto marks = [&](int f, int l) { return mark_w(f, l); };
                if (last < n && used + tabs[static_cast<std::size_t>(last)].w + 1 + marks(first, last + 1) <= room) {
                    used += tabs[static_cast<std::size_t>(last++)].w + 1;
                    grew = true;
                }
                if (first > 0 && used + tabs[static_cast<std::size_t>(first - 1)].w + 1 + marks(first - 1, last) <= room) {
                    used += tabs[static_cast<std::size_t>(--first)].w + 1;
                    grew = true;
                }
            }
        }
    }
    if (n > 0 && (first > 0 || last < n)) {
        // scrolled: what's left of the room goes to the names on show, yours first
        int used = mark_w(first, last);
        for (int k = first; k < last; ++k) used += tabs[static_cast<std::size_t>(k)].w + 1;
        std::vector<int> order{cpos};
        for (int k = first; k < last; ++k)
            if (k != cpos) order.push_back(k);
        for (bool grew = true; grew;) {
            grew = false;
            for (const int j : order) {
                auto& t = tabs[static_cast<std::size_t>(j)];
                const int want = std::min(text_width(t.label), 24), was = t.nw, was_w = t.w;
                if (t.nw >= want) continue;
                t.nw = t.nw == 0 ? std::min(3, want) : t.nw + 1;
                t.w = width_of(t);
                if (used - was_w + t.w > room) t.nw = was, t.w = was_w;
                else used += t.w - was_w, grew = true;
            }
        }
        for (int k = first; k < last; ++k) {
            auto& t = tabs[static_cast<std::size_t>(k)];
            t.name = t.nw > 0 ? fit(t.label, t.nw) + t.panes : std::string{};
        }
    }
    // show scroll markers when they fit; on a very narrow bar, keep the current tab visible
    int shown_w = 0;
    for (int k = first; k < last; ++k) shown_w += tabs[static_cast<std::size_t>(k)].w + 1;
    const bool marks = shown_w + mark_w(first, last) <= room;
    if (!marks && n > 0 && cpos >= first && cpos < last) {  // no markers: their room goes to your name
        auto& me = tabs[static_cast<std::size_t>(cpos)];
        const int want = std::min(text_width(me.label), 24);
        while (me.nw < want) {
            const int was = me.nw, was_w = me.w;
            me.nw = me.nw == 0 ? std::min(3, want) : me.nw + 1;
            me.w = width_of(me);
            if (shown_w - was_w + me.w > room) { me.nw = was, me.w = was_w; break; }
            shown_w += me.w - was_w;
        }
        me.name = me.nw > 0 ? fit(me.label, me.nw) + me.panes : std::string{};
    }
    if (first > 0 && marks) left.push_back(span("‹" + std::to_string(first) + " ", ink(c::overlay0, c::mantle), Target{Hit::tab, first - 1}));
    for (int k = first; k < last; ++k) {
        const Tab& t = tabs[static_cast<std::size_t>(k)];
        const bool is_cur = t.i == cur;
        const bool held = dragging && t.i == v.drag_from;  // the one in your hand
        const Target tg{Hit::tab, dragging ? k : t.i}, close{Hit::tab_close, t.i};
        const bool h = !dragging && (hov(tg) || hov(close));
        const std::uint32_t bg = held ? acc : is_cur ? c::surface1 : h ? c::surface0 : c::mantle;
        std::vector<Element> kids;
        kids.push_back(span(" ", ink(c::text, bg)));
        if (h && !v.active) {
            // hovering offers ✕ in place of the number (same width: nothing moves)
            const bool hc = hov(close);
            kids.push_back(span(pad("✕", text_width(t.num)), ink(hc ? c::crust : c::red, hc ? c::red : bg, true), close));
        } else {
            kids.push_back(span(t.num, ink(held ? c::crust : is_cur ? acc : c::overlay0, bg, true)));
        }
        kids.push_back(span(" ", ink(c::text, bg)));  // (cell_box pads to t.w: no trailing space needed when it's the number alone)
        if (!t.name.empty()) kids.push_back(span(t.name, ink(held ? c::crust : is_cur ? c::text : h ? c::subtext1 : c::subtext0, bg, is_cur || held)));
        if (!t.extra.empty()) kids.push_back(span(t.name.empty() ? t.extra.substr(1) : t.extra, ink(t.extra_fg, bg, true)));
        if (!t.name.empty() || !t.extra.empty()) kids.push_back(span(" ", ink(c::text, bg)));
        left.push_back(cell_box(t.w, bg, std::move(kids), tg));
        left.push_back(span(" ", ink(c::text, c::mantle)));
    }
    if (last < n && marks) left.push_back(span(std::to_string(n - last) + "› ", ink(c::overlay0, c::mantle), Target{Hit::tab, last}));
    const Target add{Hit::add, -1};
    left.push_back(span(tiny ? "＋" : " ＋ ", ink(hov(add) ? c::crust : c::green, hov(add) ? c::green : c::mantle, true), add));

    std::vector<Element> row = std::move(left);
    row.push_back(spacer(c::mantle));
    for (auto& e : right) row.push_back(std::move(e));
    const Element root = hstack().width(m::Dimension::fixed(width)).height(m::Dimension::fixed(1)).bg(col(c::mantle))(std::move(row));
    Canvas cv = raster(root, width, 1, c::subtext0, c::mantle);
    // the logo pill: a mauve → pink sheen (brighter under the pointer)
    if (hov(logo) || v.active) cv.tint_bg(0, 0, logo_w, acc2, c::peach);
    else cv.tint_bg(0, 0, logo_w, acc, acc2);
    if (v.shine >= 0.f && logo_w > 1) {
        // a light crossing the chip (a window opened): a soft band, slanted
        // by nothing but its falloff, from left to right
        const float band = -4.f + v.shine * (static_cast<float>(logo_w) + 8.f);
        for (int x = 0; x < logo_w; ++x) {
            const float d = std::abs(static_cast<float>(x) - band);
            if (d >= 4.f) continue;
            const float k = 1.f - d / 4.f;
            const std::uint32_t base_bg = mix(hov(logo) || v.active ? acc2 : acc, hov(logo) || v.active ? c::peach : acc2,
                                              static_cast<float>(x) / static_cast<float>(logo_w - 1));
            cv.recolor(x, 0, c::crust, mix(base_bg, 0xffffff, 0.7f * k * k));
        }
    }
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
//  │ + Tab   + Window   › Rename   ← Detach   ? Keys      ↑↓ ↵ esc │
//  ╰──────────────────────────────────────────────────────────────────╯

// Full-width window and shell lists put the live preview above the list. Other
// panels keep the compact side-by-side or preview-below layout.
constexpr int kStackedPreviewMin = 6;
constexpr int kSideBySide = 110;
constexpr int kListMin = 46, kListMax = 80;

PanelLayout panel_layout(int width, int height, int items, bool zoom, bool preview_above) {
    PanelLayout l;
    const int inner_w = width - 2, body_h = std::max(1, height - 3);  // borders + footer
    if (preview_above) {
        l.list_w = inner_w;
        l.list_rows = body_h;
        // The list gets every row it needs; the preview keeps at least a
        // third of the body (never under kStackedPreviewMin). Capping the
        // list at a third instead scrolled windows and "New window" out of
        // sight as soon as a few windows existed.
        const int preview_min = std::max(kStackedPreviewMin, body_h / 3);
        const int list_rows = std::min(std::max(items, 1), body_h - preview_min - 1);
        if (list_rows < 1) return l;
        const int preview_h = body_h - list_rows - 1;
        l.list_rows = list_rows;
        l.list_y = 1 + preview_h + 1;
        l.pv_x = 2;
        l.pv_y = 1;
        l.pv_w = width - 4;
        l.pv_h = preview_h;
        l.stacked = true;
        l.preview_above = true;
        return l;
    }
    if (zoom) {  // the preview takes the whole body
        l.list_w = 0;
        l.list_rows = 0;
        l.pv_x = 2;
        l.pv_y = 1;
        l.pv_w = width - 4;
        l.pv_h = body_h;
        return l;
    }
    l.list_w = inner_w;
    l.list_rows = body_h;
    if (inner_w >= kSideBySide) {
        l.list_w = std::clamp(inner_w * 11 / 20, kListMin, kListMax);
        l.pv_x = 1 + l.list_w + 2;  // after the list, a separator and a gap
        l.pv_y = 1;
        l.pv_w = width - 2 - l.pv_x;
        l.pv_h = body_h;
    } else if (body_h - (items + 1) - 1 >= kStackedPreviewMin) {
        l.stacked = true;
        l.list_rows = items + 1;
        l.pv_x = 2;
        l.pv_y = 1 + l.list_rows + 1;  // under a separator row
        l.pv_w = width - 4;
        l.pv_h = body_h - l.list_rows - 1;
    }
    return l;
}

int panel_height(int items, int program_rows, int width, bool full_preview) {
    if (full_preview) return std::max(8, program_rows - 1);
    const int list = items + 1;  // and the "new window" row
    const int inner_w = width - 2;
    int want = list + 3;         // borders and the footer
    if (inner_w >= kSideBySide) want = std::max(list, 14) + 3;            // room for a real preview
    else want = list + 1 + 10 + 3;                                          // list, separator, preview
    const int cap = std::max(8, program_rows * 65 / 100);
    return std::clamp(want, 8, std::max(1, std::min(cap, program_rows)));
}

int panel_list_rows(int height, int width, int items, bool preview_above) {
    if (width <= 0) return std::max(1, height - 3);
    return panel_layout(width, height, items, false, preview_above).list_rows;
}

namespace {

/// The menu's own buttons, one look for all: the symbol in the accent, the
/// words quiet, the accent filling it under the pointer. (Colour is kept
/// for meaning -- red for a destructive confirm -- not to tell buttons apart.)
Element foot_button(const std::string& label, Target t, bool hovered) {
    const std::uint32_t bg = hovered ? acc : c::surface0;
    std::size_t sp = label.find(' ');
    if (sp == std::string::npos) sp = label.size();
    std::vector<Element> kids;
    kids.push_back(span(" " + label.substr(0, sp), ink(hovered ? c::crust : acc, bg, true)));
    if (sp < label.size()) kids.push_back(span(label.substr(sp), ink(hovered ? c::crust : c::subtext1, bg, hovered)));
    kids.push_back(span(" ", ink(c::text, bg)));
    Element e = hstack().bg(col(bg))(std::move(kids));
    return (std::move(e) | m::dsl::hit(hid(t))).build();
}

Element button(std::string label, std::uint32_t accent, Target t, bool hovered) {
    return span(" " + std::move(label) + " ", ink(hovered ? c::crust : accent, hovered ? accent : c::surface0, true), t);
}

// ── keys & mouse: zero's splash ───────────────────────────────────────────────────
//
//          ████████████    ████████████    ██████████      ████████
//          ...  the website's pixel ZERO, in the accent's sheen, light passing over it
//             terminal tabs that survive · scrollback that stays yours
//
//   tabs ──────────────   panes ─────────────   windows ───────────
//    c  new tab         |  split right      s  every window
//    n  next            -  split below      /  find anything
//
//   mouse ────────────────────────────────────────────────────────
//    click  a tab to switch · + for a new tab · the window chip for every window
//
// The logo is painted onto the canvas afterwards (paint_logo): the element
// only keeps its rows free.

// The website's pixel face: 6 x 7 a letter, 2 apart.
constexpr std::string_view kLogoFace[4][7] = {
    {"######", "     #", "    # ", "   #  ", "  #   ", " #    ", "######"},
    {"######", "#     ", "#     ", "##### ", "#     ", "#     ", "######"},
    {"##### ", "#    #", "#    #", "##### ", "#  #  ", "#   # ", "#    #"},
    {" #### ", "#    #", "#    #", "#    #", "#    #", "#    #", " #### "},
};
constexpr int kLogoPx = 30;  // pixel columns: 4 letters of 6, 3 gaps of 2
bool logo_px(int px, int py) {
    if (px < 0 || py < 0 || py >= 7 || px >= kLogoPx) return false;
    const int letter = px / 8, x = px % 8;
    return x < 6 && kLogoFace[letter][py][static_cast<std::size_t>(x)] == '#';
}

/// How the keys screen lays out at this size: the logo big (a pixel a block,
/// 7 rows), small (half blocks, 4 rows) or not at all, and the key columns.
struct KeysPlan {
    int logo = 0;   // 2 big, 1 small, 0 none
    int top = 0;    // rows above the keys: the logo, the tagline, air
    int ncols = 1;
};
KeysPlan keys_plan(int inner_w, int rows) {
    KeysPlan p;
    p.ncols = inner_w >= 76 ? 3 : inner_w >= 50 ? 2 : 1;
    const int keys_rows = p.ncols == 3 ? 8 : p.ncols == 2 ? 13 : 22;  // the tallest column
    if (inner_w >= 2 * kLogoPx + 8 && rows - keys_rows >= 11) p.logo = 2, p.top = 11;
    else if (inner_w >= kLogoPx + 4 && rows - keys_rows >= 8) p.logo = 1, p.top = 8;
    return p;
}

/// The logo, centred in [x0, x0 + w), its top at y0. Each pixel column
/// takes the accent's sheen by where it is; `shine` (0..1, < 0 none) is a
/// band of light passing over it, left to right.
void paint_logo(Canvas& cv, int x0, int w, int y0, int size, float shine, std::uint32_t a1, std::uint32_t a2) {
    const int scale = size == 2 ? 2 : 1, lw = kLogoPx * scale;
    const int lx = x0 + std::max(0, (w - lw) / 2);
    const float band = shine < 0 ? -1e9f : -10.f + shine * (kLogoPx + 20.f);
    const auto face = [&](int px, int py) {
        const float t = static_cast<float>(px) / static_cast<float>(kLogoPx - 1);
        std::uint32_t col_ = mix(a1, a2, t);
        col_ = mix(col_, c::text, 0.18f * (1.f - static_cast<float>(py) / 6.f));  // lit from above
        const float d = std::abs(static_cast<float>(px) + static_cast<float>(py) * 0.6f - band);
        if (d < 4.f) col_ = mix(col_, 0xffffff, 0.75f * (1.f - d / 4.f));
        return col_;
    };
    if (size == 2) {
        for (int py = 0; py < 7; ++py)
            for (int px = 0; px < kLogoPx; ++px)
                if (logo_px(px, py))
                    for (int k = 0; k < 2; ++k) cv.put(lx + 2 * px + k, y0 + py, U'█', 1, Style{face(px, py), c::base});
        return;
    }
    // small: two pixel rows a cell, in half blocks
    for (int r = 0; r < 4; ++r)
        for (int px = 0; px < kLogoPx; ++px) {
            const bool top = logo_px(px, 2 * r), bot = logo_px(px, 2 * r + 1);
            if (!top && !bot) continue;
            const std::uint32_t f = face(px, 2 * r);
            if (top && bot) cv.put(lx + px, y0 + r, U'█', 1, Style{f, c::base});
            else cv.put(lx + px, y0 + r, top ? U'▀' : U'▄', 1, Style{f, c::base});
        }
}

Element keys_view(const PanelView& v, int inner_w, int rows) {
    const auto blank = [](int w, std::uint32_t bg) { return cell_box(w, bg, {span(" ", ink(bg, bg))}); };
    const KeysPlan plan = keys_plan(inner_w, rows);
    const std::string pk = prefix_label(v.prefix);
    const auto hov = [&](Target t) { return v.hover == t; };
    std::vector<Element> lines;
    for (int i = 0; i < plan.top; ++i) lines.push_back(spacer(c::base));  // the logo's rows (painted later)

    // the actions, by their names in keys.hpp, in three groups
    struct K { std::string key; std::string label; Target t; };
    std::vector<K> all;
    {
        int idx = 0;
        for (const auto& b : keys::bindings()) {
            const int action = idx++;
            all.push_back({std::string(1, b.keys[0]), std::string(b.name), Target{Hit::action, action}});
        }
    }
    const auto pick = [&](std::string_view name, std::string label) {
        for (const auto& k : all)
            if (k.label == name) return K{k.key, std::move(label), k.t};
        return K{"?", std::move(label), {}};
    };
    struct Group { std::string title; std::vector<K> keys; };
    const std::vector<Group> groups = {
        {"tabs", {pick("create", "new tab"), pick("next", "next"), pick("previous", "previous"), pick("last", "the last one"),
                  pick("rename", "rename"), pick("kill", "close"), K{"1-9", "go to tab n", {}}}},
        {"frames", {pick("split_right", "split right"), pick("split_down", "split below"), pick("zoom_frame", "zoom one"),
                    pick("buffers", "a shell here"), pick("next_buffer", "next shell"), pick("put_away", "new shell"),
                    pick("history", "search history")}},
        {"windows", {pick("switcher", "every window"), pick("find", "find anything"), pick("detach", "detach"),
                     pick("settings", "settings"), pick("help", "this screen"), K{pk, "send " + pk + " on", {}}}},
    };
    const int gap = 3, col_w = (inner_w - 3 - gap * (plan.ncols - 1)) / plan.ncols;
    const auto heading = [&](std::string_view t, int w) {
        return hstack().bg(col(c::base))(span(std::string(t) + " ", ink(acc, c::base, true)),
                                         span(rule(std::max(0, w - text_width(t) - 1)), ink(c::surface1, c::base)));
    };
    const auto key_row = [&](const K& k, int w) {
        const bool h = k.t.hit != Hit::none && hov(k.t);
        const int kw = 5;  // one width: the labels line up
        std::vector<Element> kids;
        const int lpad = (kw - text_width(k.key)) / 2;
        kids.push_back(cell_box(kw, h ? acc : c::surface0, {span(pad(std::string(static_cast<std::size_t>(lpad), ' ') + k.key, kw), ink(h ? c::crust : acc, h ? acc : c::surface0, true))}));
        kids.push_back(span("  " + fit(k.label, std::max(0, w - kw - 2)), ink(h ? c::text : c::subtext1, c::base)));
        kids.push_back(spacer(c::base));
        Element e = hstack().width(m::Dimension::fixed(w)).bg(col(c::base))(std::move(kids));
        if (k.t.hit == Hit::none) return e;
        return (std::move(e) | m::dsl::hit(hid(k.t))).build();
    };
    // groups into columns: one each, or the last two sharing one
    std::vector<std::vector<int>> cols_of = plan.ncols == 3 ? std::vector<std::vector<int>>{{0}, {1}, {2}}
                                         : plan.ncols == 2 ? std::vector<std::vector<int>>{{0}, {1, 2}}
                                                           : std::vector<std::vector<int>>{{0, 1, 2}};
    std::vector<Element> cols_;
    int tallest = 0;
    for (const auto& gs : cols_of) {
        std::vector<Element> col_rows;
        for (const int g : gs) {
            if (!col_rows.empty()) col_rows.push_back(blank(col_w, c::base));
            col_rows.push_back(heading(groups[static_cast<std::size_t>(g)].title, col_w));
            for (const auto& k : groups[static_cast<std::size_t>(g)].keys) col_rows.push_back(key_row(k, col_w));
        }
        tallest = std::max(tallest, static_cast<int>(col_rows.size()));
        cols_.push_back(vstack().width(m::Dimension::fixed(col_w)).bg(col(c::base))(std::move(col_rows)));
    }
    {
        std::vector<Element> row;
        row.push_back(span("   ", ink(c::text, c::base)));
        for (std::size_t i = 0; i < cols_.size(); ++i) {
            if (i) row.push_back(span(std::string(static_cast<std::size_t>(gap), ' '), ink(c::text, c::base)));
            row.push_back(std::move(cols_[i]));
        }
        row.push_back(spacer(c::base));
        lines.push_back(hstack().height(m::Dimension::fixed(tallest)).bg(col(c::base))(std::move(row)));
    }

    // the mouse, as much of it as fits
    const int used = plan.top + tallest;
    struct Ml { const char* what; std::string text; };
    const std::vector<Ml> mouse = {
        {"click", "a tab to switch · + for a new tab · the window chip for every window"},
        {"a tab", "drag to reorder · middle-click to close · double-click to rename"},
        {"wheel", "your terminal's own scrollback · over the bar: switch tabs"},
        {"select", "drag, 2× a word, 3× a line: copied · shift+drag: your terminal's"},
        {"frames", "click to type in one · 2× to zoom · drag a border to resize"},
        {"space", "in this menu: a tab at its real size, or a window's tabs as cards"},
    };
    if (const int room = rows - used - 2; room >= 1) {
        lines.push_back(blank(inner_w, c::base));
        lines.push_back(hstack().bg(col(c::base))(span("   ", ink(c::text, c::base)), heading("mouse", inner_w - 6), spacer(c::base)));
        for (int i = 0; i < std::min(room, static_cast<int>(mouse.size())); ++i)
            lines.push_back(hstack().bg(col(c::base))(span("   " + pad(mouse[static_cast<std::size_t>(i)].what, 8), ink(acc, c::base, true)),
                                                      span(fit(mouse[static_cast<std::size_t>(i)].text, std::max(0, inner_w - 13)), ink(c::subtext0, c::base)),
                                                      spacer(c::base)));
    }
    while (static_cast<int>(lines.size()) < rows) lines.push_back(spacer(c::base));
    return vstack().grow(1).bg(col(c::base))(std::move(lines));
}

// ── the theme gallery ──────────────────────────────────────────────────────
//
//  ⌕ gruv▏                         3 of 616 · ● 2 dark  ○ 1 light
//  ▌ Gruvbox Dark          ●  Aa ●●●●●●  ✓  │  Gruvbox Dark
//    Gruvbox Light         ○  Aa ●●●●●●     │  ~/src/zero  main ❯ git status
//                                              │  ...a shell session in its colours
//
// The whole of zero is already wearing the theme under the cursor (the
// client previews it live); the specimen shows what programs will look like
// in it -- the scheme's own terminal colours.

/// The logo as rows of half-block cells (4 rows, 30 columns) for a layout
/// that wants Elements, not a canvas: `color(t)` gives the colour at t, 0..1
/// across it.
template <class F>
std::vector<Element> logo_rows(F color, std::uint32_t bg, int indent) {
    std::vector<Element> out;
    for (int r = 0; r < 4; ++r) {
        std::vector<Element> k;
        k.push_back(span(std::string(static_cast<std::size_t>(std::max(0, indent)), ' '), ink(bg, bg)));
        for (int px = 0; px < kLogoPx; ++px) {
            const bool top = logo_px(px, 2 * r), bot = logo_px(px, 2 * r + 1);
            const std::uint32_t f = color(static_cast<float>(px) / static_cast<float>(kLogoPx - 1));
            k.push_back(span(top && bot ? "█" : top ? "▀" : bot ? "▄" : " ", ink(f, bg)));
        }
        k.push_back(spacer(bg));
        out.push_back(hstack().bg(col(bg))(std::move(k)));
    }
    return out;
}

/// A short shell session in a scheme's own colours (`sw`: swatch_of).
std::vector<Element> specimen(const std::vector<std::uint32_t>& sw, const ThemeInfo& t, int w, int h) {
    const std::uint32_t bg = sw[0], fg = sw[1], red = sw[2], green = sw[3], yellow = sw[4], blue = sw[5], mag = sw[6], cyan = sw[7];
    const std::uint32_t dim = mix(bg, fg, 0.5f), faint = mix(bg, fg, 0.1f);
    std::vector<Element> out;
    const auto line = [&](std::vector<Element> k) {
        if (static_cast<int>(out.size()) >= h) return;
        k.insert(k.begin(), span(" ", ink(fg, bg)));
        k.push_back(spacer(bg));
        out.push_back(cell_box(w, bg, std::move(k)));
    };
    const auto prompt = [&](std::string cmd) {
        line({span("~/src/zero", ink(cyan, bg, true)), span("  main", ink(mag, bg)), span(" ❯ ", ink(green, bg, true)),
              span(std::move(cmd), ink(fg, bg))});
    };
    line({span(fit(t.name, w - 12), ink(fg, bg, true)), span(t.dark ? "  ● dark" : "  ○ light", ink(dim, bg))});
    if (h >= 20 && w >= kLogoPx + 4) {
        // zero's logo in this scheme: its blue, magenta and red, flowing --
        // what the theme does to colour, at a glance
        out.push_back(cell_box(w, bg, {}));
        const auto flow = [&](float t) { return t < 0.5f ? mix(blue, mag, t * 2.f) : mix(mag, red, (t - 0.5f) * 2.f); };
        for (auto& e : logo_rows(flow, bg, (w - kLogoPx) / 2)) out.push_back(cell_box(w, bg, {std::move(e)}));
        out.push_back(cell_box(w, bg, {}));
    }
    line({span(std::string(static_cast<std::size_t>(std::max(0, w - 3)), ' '), ink(fg, faint))});
    prompt("git status");
    line({span("On branch ", ink(fg, bg)), span("main", ink(green, bg, true))});
    line({span("  modified:   ", ink(red, bg)), span("src/ui/view.cpp", ink(red, bg))});
    line({span("  new file:   ", ink(green, bg)), span("src/ui/theme.cpp", ink(green, bg))});
    prompt("make -j");
    line({span("[ 42%] ", ink(blue, bg, true)), span("Building CXX object theme.cpp.o", ink(fg, bg))});
    line({span("view.cpp:812: ", ink(fg, bg, true)), span("warning: ", ink(yellow, bg, true)), span("unused 'n'", ink(fg, bg))});
    line({span("view.cpp:907: ", ink(fg, bg, true)), span("error: ", ink(red, bg, true)), span("expected ';'", ink(fg, bg))});
    prompt("ls");
    line({span("build/  ", ink(blue, bg, true)), span("src/  ", ink(blue, bg, true)), span("zero*  ", ink(green, bg, true)),
          span("README.md  ", ink(fg, bg)), span("link@ ", ink(cyan, bg))});
    if (static_cast<int>(out.size()) < h)
        out.push_back(cell_box(w, bg, {span(" ", ink(fg, bg)), span("~/src/zero", ink(cyan, bg, true)), span("  main", ink(mag, bg)),
                                       span(" ❯ ", ink(green, bg, true)), span(" ", ink(bg, fg)), spacer(bg)}));
    while (static_cast<int>(out.size()) < h) out.push_back(cell_box(w, bg, {}));
    return out;
}

Element themes_view(const PanelView& v, int inner_w, int rows) {
    static const std::vector<int> none;
    const auto& list = v.themes ? *v.themes : none;
    const auto& all = themes();
    const int n = static_cast<int>(list.size());
    const bool side = inner_w >= 84;
    const int list_w = side ? std::clamp(inner_w * 9 / 20, 44, 58) : inner_w;
    const int pv_w = side ? inner_w - list_w - 1 : 0;
    const auto hov = [&](Target t) { return v.hover == t; };

    // the filter, and what it leaves
    std::vector<Element> lines;
    {
        int dark = 0;
        for (const int i : list) dark += all[static_cast<std::size_t>(i)].dark;
        std::vector<Element> k;
        k.push_back(span(" ⌕ ", ink(acc, c::surface0, true)));
        if (v.input.empty()) k.push_back(span("type to filter", ink(c::overlay0, c::surface0)));
        else k.push_back(span(fit(v.input, list_w - 8), ink(c::text, c::surface0, true)));
        k.push_back(span("▏", ink(acc, c::surface0)));
        k.push_back(spacer(c::surface0));
        const std::string count = std::to_string(n) + (v.input.empty() ? " themes" : " of " + std::to_string(all.size())) + " · ● " +
                                  std::to_string(dark) + " dark  ○ " + std::to_string(n - dark) + " light ";
        k.push_back(span(count, ink(c::overlay1, c::surface0)));
        lines.push_back(cell_box(inner_w, c::surface0, std::move(k)));
    }

    const int body_h = rows - 1;
    std::vector<Element> lrows;
    for (int r = 0; r < body_h; ++r) {
        const int i = v.scroll + r;
        if (i >= n) {
            if (i == 0) lrows.push_back(cell_box(list_w, c::base, {span("   no theme by that name", ink(c::overlay0, c::base))}));
            else lrows.push_back(cell_box(list_w, c::base, {}));
            continue;
        }
        const int ti = list[static_cast<std::size_t>(i)];
        const ThemeInfo& t = all[static_cast<std::size_t>(ti)];
        const Target tg{Hit::theme, i};
        const bool sel = i == v.selected, h = hov(tg);
        const std::uint32_t rb = sel ? c::surface0 : h ? c::mantle : c::base;
        const auto sw = swatch_of(ti);
        std::vector<Element> k;
        k.push_back(span(sel ? "▌" : " ", ink(acc, rb)));
        k.push_back(span(fit(t.name, list_w - 22), ink(sel ? c::text : c::subtext1, rb, sel)));
        k.push_back(spacer(rb));
        k.push_back(span(ti == v.theme_saved ? "✓ " : "  ", ink(c::green, rb, true)));
        k.push_back(span(t.dark ? "● " : "○ ", ink(t.dark ? c::overlay1 : c::yellow, rb)));
        k.push_back(span(" Aa ", ink(sw[1], sw[0], true)));
        for (std::size_t s = 2; s < 8; ++s) k.push_back(span("●", ink(sw[s], sw[0])));
        k.push_back(span(" ", ink(sw[1], sw[0])));
        k.push_back(span(" ", ink(c::text, rb)));
        lrows.push_back(cell_box(list_w, rb, std::move(k), tg));
    }
    Element list_col = vstack().width(m::Dimension::fixed(list_w)).bg(col(c::base))(std::move(lrows));
    if (!side) {
        lines.push_back(std::move(list_col));
        return vstack().grow(1).bg(col(c::base))(std::move(lines));
    }
    const int show = v.hover.hit == Hit::theme ? v.hover.index : v.selected;
    std::vector<Element> pv;
    if (show >= 0 && show < n) {
        const int ti = list[static_cast<std::size_t>(show)];
        pv = specimen(swatch_of(ti), all[static_cast<std::size_t>(ti)], pv_w - 2, body_h);
    }
    Element pv_col = vstack().width(m::Dimension::fixed(pv_w - 2)).bg(col(c::base))(std::move(pv));
    std::vector<Element> rule;
    for (int r = 0; r < body_h; ++r) rule.push_back(span("│ ", ink(c::surface1, c::base)));
    lines.push_back(hstack().bg(col(c::base))(std::move(list_col), vstack().width(m::Dimension::fixed(2))(std::move(rule)),
                                               std::move(pv_col), spacer(c::base)));
    return vstack().grow(1).bg(col(c::base))(std::move(lines));
}

// ── settings ────────────────────────────────────────────────────────────────────
//
//   ◆ General        │ ◉ Look · colours and motion
//  ▌◉ Look        ●1  │
//   ─ Bar            │ ▌ Theme                         ●  ↺ zero
//   ↕ Mouse         !  │     ‹ Gruvbox Dark ›  Aa ●●●●●●  12/616   ↵ gallery
//   ◫ Tabs           │     zero's colours: its own, or any of the 615 ...
//   ! Notify         │
//                     │   Accent
//                     │     [●] ●  ●  ●  ●  ●  ●  ●   mauve
//  ✓ ~/.config/zero/zero.vibe · read the moment you save it      ✎ Edit  e
//
// One section at a time, picked in the sidebar (narrow: a row of tabs).
// Each setting is a card: its name, its choices -- click one, or ←→ -- and
// what it does. A setting you've changed says so (●) with a ↺ to put the
// default back, and its section counts them.

/// `s` in lines of at most `w` cells, broken at spaces.
std::vector<std::string> wrap(std::string_view s, int w) {
    std::vector<std::string> out;
    std::string line;
    std::size_t i = 0;
    while (i < s.size()) {
        std::size_t j = s.find(' ', i);
        if (j == s.npos) j = s.size();
        const std::string word(s.substr(i, j - i));
        if (!line.empty() && text_width(line) + 1 + text_width(word) > w) out.push_back(std::exchange(line, {}));
        line += (line.empty() ? "" : " ") + word;
        i = j + 1;
    }
    if (!line.empty()) out.push_back(line);
    for (auto& l : out) l = fit(l, w);
    return out;
}

Element settings_view(const PanelView& v, int inner_w, int rows) {
    // (an empty box has no height: a blank row needs something in it)
    const auto blank = [](int w, std::uint32_t bg) { return cell_box(w, bg, {span(" ", ink(bg, bg))}); };
    static const std::vector<SettingRow> none_r;
    static const std::vector<SettingSection> none_s;
    const auto& rs = v.settings ? *v.settings : none_r;
    const auto& ss = v.sections ? *v.sections : none_s;
    const auto hov = [&](Target t) { return v.hover == t; };
    const int n = static_cast<int>(rs.size());
    const int selected = std::clamp(v.selected, 0, std::max(0, n - 1));
    const int cur_sec = n ? rs[static_cast<std::size_t>(selected)].sec : 0;
    const bool side = inner_w >= 72;
    const int side_w = side ? 25 : 0;
    const int page_w = inner_w - side_w - (side ? 1 : 0);
    const int body_h = rows - 1 - (side ? 0 : 1);  // (the last row: the file; narrow, the first: the sections)

    // ── the sections: a sidebar, or a row of tabs when narrow
    Element nav;
    {
        const auto badge = [&](std::size_t s) -> std::pair<std::string, std::uint32_t> {
            if (ss[s].key == "mouse" && v.native_state == 1) return {"!", c::yellow};  // something to set up there
            if (ss[s].changed) return {"●" + std::to_string(ss[s].changed), acc};
            return {"", c::text};
        };
        if (side) {
            std::vector<Element> col_;
            col_.push_back(blank(side_w, c::mantle));
            for (std::size_t s = 0; s < ss.size(); ++s) {
                const Target t{Hit::setting_section, static_cast<int>(s)};
                const bool on = static_cast<int>(s) == cur_sec, h = hov(t);
                const std::uint32_t bg = on ? c::surface0 : h ? c::base : c::mantle;
                const auto [b, bfg] = badge(s);
                col_.push_back(cell_box(side_w, bg,
                                        {span(on ? "▌" : " ", ink(acc, bg)), span(ss[s].icon + " ", ink(on ? acc : c::overlay1, bg, true)),
                                         span(fit(ss[s].title, side_w - 8), ink(on ? c::text : c::subtext0, bg, on)), spacer(bg),
                                         span(b + " ", ink(bfg, bg, true))},
                                        t));
            }
            while (static_cast<int>(col_.size()) < body_h) col_.push_back(blank(side_w, c::mantle));
            nav = vstack().width(m::Dimension::fixed(side_w)).bg(col(c::mantle))(std::move(col_));
        } else {
            // Names when they fit, icons when those fit, then a compact stepper.
            int full_need = 0, icon_need = 0;
            const auto icon_badge = [&](std::size_t s) {
                const auto b = badge(s).first;
                return b.substr(0, b.find_first_of("0123456789"));
            };
            for (std::size_t s = 0; s < ss.size(); ++s) {
                const auto b = badge(s).first;
                full_need += text_width(ss[s].short_title) + 3 + (b.empty() ? 0 : text_width(b) + 1);
                const auto ib = icon_badge(s);
                icon_need += text_width(ss[s].icon) + 2 + (ib.empty() ? 0 : text_width(ib) + 1);
            }
            const bool names = full_need <= inner_w;
            const bool icons = !names && icon_need <= inner_w;
            std::vector<Element> k;
            if (names || icons) {
                for (std::size_t s = 0; s < ss.size(); ++s) {
                    const Target t{Hit::setting_section, static_cast<int>(s)};
                    const bool on = static_cast<int>(s) == cur_sec, h = hov(t);
                    const auto b = badge(s);
                    const std::string label = icons ? ss[s].icon : ss[s].short_title;
                    k.push_back(span(" " + label + (b.first.empty() ? "" : " ") + " ",
                                     ink(on ? c::crust : h ? c::text : c::subtext0, on ? acc : h ? c::surface1 : c::mantle, on), t));
                    if (!b.first.empty()) k.push_back(span(icons ? icon_badge(s) : b.first,
                                                           ink(on ? c::crust : b.second, on ? acc : c::mantle, true), t));
                    if (names) k.push_back(span(" ", ink(c::text, c::mantle)));
                }
            } else {
                bool previous = cur_sec > 0, next = cur_sec + 1 < static_cast<int>(ss.size());
                if (inner_w < 3 && previous && next) previous = false;  // leave a cell for the current section
                const int center_w = std::max(0, inner_w - static_cast<int>(previous) - static_cast<int>(next));
                if (previous) k.push_back(span("‹", ink(c::overlay1, c::mantle, true),
                                               {Hit::setting_section, cur_sec - 1}));
                std::string current = ss[static_cast<std::size_t>(cur_sec)].icon + " " +
                                      ss[static_cast<std::size_t>(cur_sec)].short_title;
                const auto b = badge(static_cast<std::size_t>(cur_sec)).first;
                if (!b.empty()) current += " " + b;
                if (center_w > 0)
                    k.push_back(span(fit(current, center_w), ink(c::text, c::surface0, true),
                                     {Hit::setting_section, cur_sec}));
                if (next) k.push_back(span("›", ink(c::overlay1, c::mantle, true),
                                           {Hit::setting_section, cur_sec + 1}));
            }
            nav = cell_box(inner_w, c::mantle, std::move(k));
        }
    }

    // ── the page: the section's settings, as cards
    std::vector<std::vector<Element>> cards;  // each: its rows
    std::vector<int> card_of;                 // setting index per card
    std::vector<Element> head;
    const int pad = 2, inner = page_w - pad - 1;
    if (cur_sec < static_cast<int>(ss.size())) {
        const auto& sec = ss[static_cast<std::size_t>(cur_sec)];
        head.push_back(cell_box(page_w, c::base, {span(std::string(pad - 1, ' ') + sec.icon + " ", ink(acc, c::base, true)),
                                                  span(sec.title, ink(c::text, c::base, true)),
                                                  span("  " + fit(sec.about, std::max(4, page_w - text_width(sec.title) - 8)), ink(c::overlay1, c::base))}));
        head.push_back(blank(page_w, c::base));
        if (sec.key == "mouse") {  // how the wheel scrolls in this terminal, and a button to make it native
            const std::string term = v.term_name.empty() ? std::string("this terminal") : std::string(v.term_name);
            std::string state, how;
            std::uint32_t dot = c::yellow;
            switch (v.native_state) {
                case 3: state = "native scrollback, clicks work while scrolled"; dot = c::green; break;
                case 2: state = "asking " + term + "…"; dot = c::overlay1; break;
                case 1: state = "wheel lends the mouse for a moment"; how = " ✦ Set up native scrolling  s "; break;
                default: state = "the wheel is " + term + "'s own"; dot = c::green; break;
            }
            const Target st{Hit::native_setup, -1};
            std::vector<Element> k;
            k.push_back(span(std::string(pad - 1, ' ') + "● ", ink(dot, c::mantle, true)));
            k.push_back(span(term + "  ", ink(c::text, c::mantle, true)));
            k.push_back(span(fit(state, std::max(8, page_w - text_width(term) - text_width(how) - 6)), ink(c::subtext0, c::mantle)));
            k.push_back(spacer(c::mantle));
            if (!how.empty()) k.push_back(span(how, ink(hov(st) ? c::crust : acc, hov(st) ? acc : c::surface0, true), st));
            k.push_back(span(" ", ink(c::text, c::mantle)));
            head.push_back(cell_box(page_w, c::mantle, std::move(k)));
            head.push_back(blank(page_w, c::base));
        }
    }
    for (int i = 0; i < n; ++i) {
        const auto& r = rs[static_cast<std::size_t>(i)];
        if (r.sec != cur_sec) continue;
        const bool sel = i == selected;
        const Target row_t{Hit::setting, i};
        const bool h = hov(row_t);
        const std::uint32_t rb = sel ? c::surface0 : h ? c::mantle : c::base;
        const std::string bar = sel ? "▌" : " ";
        std::vector<Element> card;
        // its name, and -- changed -- a mark and the way back
        {
            std::vector<Element> k;
            k.push_back(span(bar, ink(acc, rb)));
            k.push_back(span(" " + r.label, ink(sel ? c::text : c::subtext1, rb, true)));
            if (r.picked != 0) k.push_back(span("  ●", ink(acc, rb, true)));
            k.push_back(spacer(rb));
            if (r.picked != 0 && !r.choices.empty()) {
                const Target rt{Hit::setting_reset, i};
                k.push_back(span(" ↺ " + fit(r.choices[0], 18) + " ", ink(hov(rt) ? c::crust : c::overlay1, hov(rt) ? acc : rb, hov(rt)), rt));
            }
            k.push_back(span(" ", ink(c::text, rb)));
            card.push_back(cell_box(page_w, rb, std::move(k), row_t));
        }
        // its choices
        {
            std::vector<Element> k;
            k.push_back(span(bar + "   ", ink(acc, rb)));
            if (!r.strip.empty()) {
                // a theme: ‹ its name › and its colours, ground first -- ←→ steps, ↵ the gallery
                const int nc = static_cast<int>(r.choices.size());
                const Target prev{Hit::setting_choice, i * kChoiceStride + (r.picked + nc - 1) % nc};
                const Target next{Hit::setting_choice, i * kChoiceStride + (r.picked + 1) % nc};
                const Target open{Hit::btn_theme, -1};
                k.push_back(span(" ‹ ", ink(hov(prev) ? c::crust : c::overlay1, hov(prev) ? acc : c::surface0, true), prev));
                k.push_back(span(" " + fit(r.choices[static_cast<std::size_t>(r.picked)], 22) + " ", ink(c::crust, acc, true), open));
                k.push_back(span(" › ", ink(hov(next) ? c::crust : c::overlay1, hov(next) ? acc : c::surface0, true), next));
                k.push_back(span("  ", ink(c::text, rb)));
                if (r.strip.size() >= 8) {
                    k.push_back(span(" Aa ", ink(r.strip[1], r.strip[0], true), open));
                    for (std::size_t s = 2; s < 8; ++s) k.push_back(span("●", ink(r.strip[s], r.strip[0]), open));
                    k.push_back(span(" ", ink(r.strip[1], r.strip[0]), open));
                }
                k.push_back(span("  " + std::to_string(r.picked + 1) + "/" + std::to_string(nc) + "  ", ink(c::overlay0, rb)));
                k.push_back(span(" ▤ all ", ink(hov(open) ? c::crust : acc, hov(open) ? acc : c::surface0, true), open));
            } else if (!r.swatches.empty()) {
                for (int ci = 0; ci < static_cast<int>(r.choices.size()); ++ci) {  // colours: a swatch each, ringed when chosen
                    const Target t{Hit::setting_choice, i * kChoiceStride + ci};
                    const bool on = ci == r.picked;
                    const std::uint32_t sw = r.swatches[static_cast<std::size_t>(ci)];
                    k.push_back(span(on ? "▐" : " ", ink(c::surface2, rb), t));
                    k.push_back(span("●", ink(sw, on ? c::surface2 : hov(t) ? c::surface1 : rb, true), t));
                    k.push_back(span(on ? "▌" : " ", ink(c::surface2, rb), t));
                }
                k.push_back(span("  " + r.choices[static_cast<std::size_t>(r.picked)], ink(c::subtext0, rb)));
            } else {
                for (int ci = 0; ci < static_cast<int>(r.choices.size()); ++ci) {
                    const Target t{Hit::setting_choice, i * kChoiceStride + ci};
                    const bool on = ci == r.picked, hc = hov(t);
                    k.push_back(span((on ? " ● " : " ○ ") + r.choices[static_cast<std::size_t>(ci)] + " ",
                                     ink(on ? c::crust : hc ? c::text : c::subtext0, on ? acc : hc ? c::surface1 : c::surface0, on), t));
                    k.push_back(span(" ", ink(c::text, rb)));
                }
            }
            k.push_back(spacer(rb));
            card.push_back(cell_box(page_w, rb, std::move(k), row_t));
        }
        // what it does: in full when it's the one you're on
        {
            const auto lines = wrap(r.help, inner - 4);
            const int show = sel ? std::min<int>(3, static_cast<int>(lines.size())) : 1;
            for (int l = 0; l < show && l < static_cast<int>(lines.size()); ++l) {
                std::string text = lines[static_cast<std::size_t>(l)];
                if (!sel && lines.size() > 1) text = fit(text + " …", inner - 4);
                if (sel && l == 2 && lines.size() > 3) text = fit(text + " …", inner - 4);
                card.push_back(cell_box(page_w, rb, {span(bar + "    ", ink(acc, rb)), span(text, ink(sel ? c::subtext0 : c::overlay0, rb).with_italic())}, row_t));
            }
        }
        card.push_back(blank(page_w, c::base));
        cards.push_back(std::move(card));
        card_of.push_back(i);
    }
    // what fits: from the first card, or later so the one you're on shows
    std::vector<Element> page = std::move(head);
    {
        const int room = body_h - static_cast<int>(page.size());
        std::size_t first = 0, sel_card = 0;
        for (std::size_t k = 0; k < card_of.size(); ++k)
            if (card_of[k] == selected) sel_card = k;
        const auto height = [&](std::size_t a, std::size_t b) {
            int hgt = 0;
            for (std::size_t k = a; k <= b && k < cards.size(); ++k) hgt += static_cast<int>(cards[k].size());
            return hgt;
        };
        while (first < sel_card && height(first, sel_card) > room) ++first;
        if (first > 0) page.push_back(cell_box(page_w, c::base, {span(std::string(pad + 2, ' ') + "▲ more", ink(c::overlay0, c::base))}));
        for (std::size_t k = first; k < cards.size(); ++k)
            for (auto& e : cards[k])
                if (static_cast<int>(page.size()) < body_h) page.push_back(std::move(e));
        while (static_cast<int>(page.size()) < body_h) page.push_back(blank(page_w, c::base));
    }
    Element page_col = vstack().width(m::Dimension::fixed(page_w)).bg(col(c::base))(std::move(page));

    // ── the file, last: where it is (or what's wrong with it), and a way into it
    Element file;
    {
        const Target ed{Hit::btn_edit_config, -1};
        const std::string btn = " ✎ Edit zero.vibe  e ";
        std::string path(v.settings_path);
        if (const char* home = std::getenv("HOME"); home && *home && path.starts_with(home)) path = "~" + path.substr(std::string_view(home).size());
        std::vector<Element> k;
        if (!v.settings_problem.empty())
            k.push_back(span(" ⚠ " + fit(std::string(v.settings_problem), inner_w - text_width(btn) - 5), ink(c::peach, c::mantle, true)));
        else
            k.push_back(span(" ✓ " + fit(path + " · every change is saved there, and it's read the moment you save it", inner_w - text_width(btn) - 5),
                             ink(c::overlay1, c::mantle)));
        k.push_back(spacer(c::mantle));
        k.push_back(span(btn, ink(hov(ed) ? c::crust : c::text, hov(ed) ? acc : c::surface0, true), ed));
        k.push_back(span(" ", ink(c::text, c::mantle)));
        file = cell_box(inner_w, c::mantle, std::move(k));
    }

    if (side)
        return vstack().grow(1).bg(col(c::base))(
            hstack().bg(col(c::base))(std::move(nav), span(" ", ink(c::text, c::base)), std::move(page_col)), std::move(file));
    return vstack().grow(1).bg(col(c::base))(std::move(nav), std::move(page_col), std::move(file));
}

// ── the live preview ──────────────────────────────────────────────────────
//
// A tab's real screen, in its real colours: the server sends the rows that
// show something (around the cursor when there are more than fit), zero
// crops them to the box -- keeping the cursor in view -- and fades the edges
// where the screen goes on, so a cut-off line reads as "more this way"
// rather than as broken text.

std::uint32_t blend(std::uint32_t a, std::uint32_t b, float t) {
    const auto ch = [&](int sh) {
        const float x = static_cast<float>((a >> sh) & 255), y = static_cast<float>((b >> sh) & 255);
        return static_cast<std::uint32_t>(x + (y - x) * t + 0.5f) << sh;
    };
    return ch(16) | ch(8) | ch(0);
}

std::size_t next_cp(std::string_view s, std::size_t i, char32_t& cp) {
    const auto b = static_cast<unsigned char>(s[i]);
    std::size_t n = b < 0x80 ? 1 : (b >> 5) == 6 ? 2 : (b >> 4) == 14 ? 3 : (b >> 3) == 30 ? 4 : 1;
    if (i + n > s.size()) n = 1;
    cp = n == 1 ? b : b & (0x7f >> n);
    for (std::size_t k = 1; k < n; ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3f);
    return n;
}

const std::vector<Machine>* g_machines = nullptr;  // set by panel() for the preview
Target g_hover;                                    // ...and what's under the mouse

void tab_grid(Canvas& cv, const proto::WindowInfo& w, const std::vector<int>& item_of, int x0, int y0, int W, int H,
              const Target& hover, std::int64_t now_ms, bool own, std::uint32_t own_tab, const proto::ScreenShot* here,
              int focus_item = -1);

void paint_screen(Canvas& cv, const proto::ScreenShot& shot, int W, int H);

const proto::ScreenShot* shell_screen(const proto::Windows& ws, std::uint32_t id) {
    const proto::ScreenShot* shot = nullptr;
    for (const auto& w : ws.list) {
        for (const auto& b : w.buffers)
            if (b.id == id) shot = &b.screen;
        for (const auto& t : w.tabs)
            if (t.id == id && t.panes <= 1) shot = &t.screen;  // the watched tab updates incrementally
    }
    return shot;
}

/// The shell list already names the selection and its process/folder; this
/// pane is only its live screen, with every row available to the preview.
void paint_shell_preview(Canvas& cv, const PanelLayout& L, const proto::Windows& ws, const Found& f,
                        const proto::ScreenShot* here = nullptr, std::uint32_t here_shell = 0) {
    const int x0 = L.pv_x, y0 = L.pv_y, pw = L.pv_w, ph = L.pv_h;
    const auto id = static_cast<std::uint32_t>(f.target.index);
    const proto::ScreenShot* shot = shell_screen(ws, id);
    if ((!shot || shot->rows.empty()) && id == here_shell && here && !here->rows.empty()) shot = here;
    if (!shot || shot->rows.empty() || pw < 4 || ph <= 0) {
        if (ph > 0) cv.text(x0, y0, "…", Style{c::overlay0, c::base});
        return;
    }
    const int h = ph;
    proto::ScreenShot tail = *shot;
    int last = shot->cursor ? static_cast<int>(shot->cursor_row) : -1;
    for (int k = static_cast<int>(shot->rows.size()) - 1; k > last; --k) {
        bool any = false;
        for (const auto& run : shot->rows[static_cast<std::size_t>(k)])
            if (run.text.find_first_not_of(' ') != std::string::npos || run.bg != proto::kDefaultColor) any = true;
        if (any) last = k;
    }
    // a log reads from its newest line up; a full-screen program (vim, htop)
    // from its top, the way it's laid out
    const bool whole_screen = last + 1 >= static_cast<int>(shot->rows.size()) - 1 && static_cast<int>(shot->cursor_row) < h;
    const int first = whole_screen ? 0 : std::max(0, last + 1 - h);
    tail.rows.assign(shot->rows.begin() + first, shot->rows.begin() + std::max(first, last + 1));
    tail.cursor_row = static_cast<std::uint16_t>(std::max(0, static_cast<int>(shot->cursor_row) - first));
    tail.cursor = shot->cursor && static_cast<int>(shot->cursor_row) >= first;
    Canvas inner(pw, h, Style{proto::kDefaultColor, proto::kDefaultColor});
    paint_screen(inner, tail, pw, h);
    cv.blit(inner, x0, y0);
}

void paint_preview(Canvas& cv, const PanelLayout& L, const proto::Windows& ws, const std::vector<Item>& items, int show,
                   std::int64_t now_ms, bool zoom) {
    const int n = static_cast<int>(items.size());
    const int x0 = L.pv_x, y0 = L.pv_y, pw = L.pv_w, ph = L.pv_h;
    if (show < 0 || show >= n) {  // the "new window" row
        cv.text(x0, y0, "a new window", Style{c::text, c::base, true});
        cv.text(x0, y0 + 1, "one tab, in this directory; it keeps running", Style{c::overlay1, c::base}, {}, x0 + pw);
        cv.text(x0, y0 + 2, "when you leave. open it with a click or `zero <name>`", Style{c::overlay0, c::base}, {}, x0 + pw);
        return;
    }
    const Item it = items[static_cast<std::size_t>(show)];
    if (it.machine >= 0 && it.remote >= 0) {  // a window over there: its tabs
        if (!g_machines || it.machine >= static_cast<int>(g_machines->size())) return;
        const Machine& mc = (*g_machines)[static_cast<std::size_t>(it.machine)];
        if (it.remote >= static_cast<int>(mc.windows.size())) return;
        const RemoteWin& rw = mc.windows[static_cast<std::size_t>(it.remote)];
        if (!rw.cards.empty() && pw >= 20 && ph >= 6) {  // its tabs' last lines: those, as cards
            int x = cv.text(x0, y0, "⇄ " + rw.name, Style{c::teal, c::base, true}, {}, x0 + pw);
            cv.text(x, y0, "  @ " + mc.host + " · " + rw.detail, Style{c::overlay0, c::base}, {}, x0 + pw);
            proto::WindowInfo w;
            w.name = rw.name;
            w.tabs = rw.cards;
            std::vector<int> item_of(w.tabs.size(), show);  // (a click on any of them opens the window there)
            tab_grid(cv, w, item_of, x0, y0 + 2, pw, ph - 2, g_hover, 0, false, 0, nullptr);
            return;
        }
        int y = y0;
        int x = cv.text(x0, y, mc.host, Style{c::teal, c::base, true}, {}, x0 + pw);
        x = cv.text(x, y, " › ", Style{c::surface2, c::base}, {}, x0 + pw);
        cv.text(x, y++, rw.name, Style{c::lavender, c::base, true}, {}, x0 + pw);
        cv.text(x0, y++, rw.detail, Style{c::overlay1, c::base}, {}, x0 + pw);
        ++y;
        for (std::size_t k = 0; k < rw.tabs.size() && y < y0 + ph - 3; ++k)
            cv.text(x0, y++, std::to_string(k + 1) + "  " + rw.tabs[k], Style{c::subtext0, c::base}, {}, x0 + pw);
        ++y;
        cv.text(x0, std::min(y, y0 + ph - 1), "↵  open it: this terminal goes to " + mc.host, Style{c::green, c::base}, {}, x0 + pw);
        return;
    }
    if (it.machine >= 0) {  // a machine: where ↵ takes you
        if (!g_machines || it.machine >= static_cast<int>(g_machines->size())) return;
        const Machine& mc = (*g_machines)[static_cast<std::size_t>(it.machine)];
        int y = y0;
        cv.text(x0, y++, "⇄ " + mc.host, Style{c::teal, c::base, true}, {}, x0 + pw);
        cv.text(x0, y++, "your windows on " + mc.host + ", over ssh", Style{c::overlay1, c::base}, {}, x0 + pw);
        ++y;
        if (!mc.window.empty()) cv.text(x0, y++, "you were in: " + mc.window + " · " + mc.when, Style{c::subtext0, c::base}, {}, x0 + pw);
        else cv.text(x0, y++, "last there: " + mc.when, Style{c::subtext0, c::base}, {}, x0 + pw);
        ++y;
        cv.text(x0, y++, "↵  go there: the same window, the same tab", Style{c::green, c::base}, {}, x0 + pw);
        cv.text(x0, y++, "   your windows here keep running", Style{c::overlay0, c::base}, {}, x0 + pw);
        cv.text(x0, y++, "   a dropped connection reconnects by itself", Style{c::overlay0, c::base}, {}, x0 + pw);
        cv.text(x0, y++, "✕  forget this machine", Style{c::overlay0, c::base}, {}, x0 + pw);
        return;
    }
    const auto& w = ws.list[static_cast<std::size_t>(it.window)];
    if (it.is_frame() || it.is_shell()) {  // a frame, or a hidden shell: that shell, live
        Found f;
        f.kind = Found::Kind::buffer;
        std::uint32_t id = 0;
        if (it.is_shell()) {
            const auto& b = w.buffers[static_cast<std::size_t>(it.shell)];
            id = b.id, f.title = b.label, f.detail = b.running ? "hidden · ● running" : "hidden";
        } else {
            const auto& tb = w.tabs[static_cast<std::size_t>(it.tab)];
            id = tb.frames[static_cast<std::size_t>(it.frame)];
            f.title = "shell";
            for (const auto& x : w.tabs)
                if (x.id == id) f.title = x.label;
            for (const auto& b : w.buffers)  // (its own name: a tab's label may speak for another shell)
                if (b.id == id) f.title = b.label;
            f.detail = "frame " + std::to_string(it.frame + 1) + " of tab " + std::to_string(it.tab + 1) + (it.frame == tb.focus_frame ? " · has the keys" : "");
        }
        f.target = {Hit::buffer, static_cast<int>(id)};
        paint_shell_preview(cv, L, ws, f);
        return;
    }
    const proto::TabInfo* t = nullptr;  // a window previews the tab it shows
    if (it.tab >= 0) t = &w.tabs[static_cast<std::size_t>(it.tab)];
    else
        for (const auto& x : w.tabs)
            if (x.id == w.active) t = &x;
    if (!t && !w.tabs.empty()) t = &w.tabs.front();
    if (!t) return;
    if (it.is_window() && w.tabs.size() > 1 && !zoom && pw >= 20 && ph >= 6) {  // a window: all its tabs, as cards
        int x = cv.text(x0, y0, w.name, Style{c::lavender, c::base, true}, {}, x0 + pw);
        cv.text(x, y0, "  " + std::to_string(w.tabs.size()) + " tabs · click one to open it", Style{c::overlay0, c::base}, {}, x0 + pw);
        std::vector<int> item_of(w.tabs.size(), show);
        for (int i = 0; i < n; ++i)
            if (items[static_cast<std::size_t>(i)].window == it.window && items[static_cast<std::size_t>(i)].is_tab() &&
                items[static_cast<std::size_t>(i)].machine < 0)
                item_of[static_cast<std::size_t>(items[static_cast<std::size_t>(i)].tab)] = i;
        tab_grid(cv, w, item_of, x0, y0 + 2, pw, ph - 2, g_hover, now_ms, false, 0, nullptr);
        return;
    }
    const auto& shot = t->screen;

    // A compact version of the same identity pill used at full preview size.
    int position = 0, total = 0;
    if (zoom)
        for (int i = 0; i < n; ++i)
            if (items[static_cast<std::size_t>(i)].is_tab()) {
                ++total;
                if (i <= show) position = total;
            }
    tab_pill(cv, x0, y0, pw, w, *t, now_ms, position, total);

    // the screen well: use the same terminal-cell painter as fullscreen and cards
    const int sy = y0 + 1, sh = ph - 1;
    if (sh <= 0) return;
    Canvas screen(pw, sh, Style{proto::kDefaultColor, proto::kDefaultColor});
    paint_screen(screen, shot, pw, sh);
    if (shot.rows.empty()) screen.text(2, 1, "…", Style{c::overlay0, proto::kDefaultColor});
    cv.blit(screen, x0, sy);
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

Canvas staged(const PanelView& v, int width, int height);
namespace {
Canvas zoomed(const PanelView& v, int width, int height);
}

Canvas panel(const PanelView& v, int width, int height) {
    if (v.zoom && v.mode == PanelMode::list && !v.card) return zoomed(v, width, height);
    if (v.stage && !v.card) return staged(v, width, height);
    acc = v.accent;
    acc2 = v.accent2;
    static const proto::Windows empty;
    static const std::vector<Machine> no_machines;
    const proto::Windows& ws = v.windows ? *v.windows : empty;
    const auto& machines = v.machines ? *v.machines : no_machines;
    g_machines = &machines;
    g_hover = v.hover;
    const std::vector<Item> items = panel_items(ws, machines, v.pick_buffers ? v.current_window : 0);
    const int n = static_cast<int>(items.size());
    int ntabs = 0;
    for (const auto& w : ws.list) ntabs += static_cast<int>(w.tabs.size());
    const auto hov = [&](Target t) { return v.hover == t; };
    const int W = width, H = height;
    const int inner_w = W - 2;
    const int rows = std::max(1, H - 3);  // body rows (keys, settings)
    const bool zoom = v.zoom && v.mode == PanelMode::list;
    const bool search = v.mode == PanelMode::search;
    static const std::vector<Found> no_found;
    const auto& found = v.found ? *v.found : no_found;
    const int nfound = static_cast<int>(found.size());
    const bool preview_above = v.pick_buffers || (v.mode == PanelMode::list && !v.card);
    const int layout_items =
        search ? std::max(nfound, 1) : n + ((v.mode == PanelMode::list && !v.pick_buffers) ? 1 : 0);
    PanelLayout L = panel_layout(W, H, layout_items, zoom, preview_above);
    if (v.card) {  // floating over the stage: the list alone (the stage is the preview)
        L = PanelLayout{};
        L.list_w = inner_w;
        L.list_rows = std::max(1, H - 3);
    }
    const int list_w = L.list_w;
    // the row the preview shows: what's under the mouse, else the selection
    int show = v.hover.hit == Hit::row || v.hover.hit == Hit::row_rename || v.hover.hit == Hit::row_close
                   ? v.hover.index
                   : v.selected;
    const Found* picked = nullptr;  // search: the result the preview is about
    if (search) {
        const int f = v.hover.hit == Hit::found ? v.hover.index : v.selected;
        picked = f >= 0 && f < nfound ? &found[static_cast<std::size_t>(f)] : nullptr;
        show = picked && picked->item >= 0 ? picked->item : -2;
    }

    // ── body
    Element body;
    if (v.mode == PanelMode::keys) {
        body = keys_view(v, inner_w, rows);
    } else if (v.mode == PanelMode::settings) {
        body = settings_view(v, inner_w, rows);
    } else if (v.mode == PanelMode::themes) {
        body = themes_view(v, inner_w, rows);
    } else if (zoom && !v.card) {
        body = spacer(c::base);  // the full-screen preview is painted over it; cards still show the menu rows
    } else if (search) {
        // results: what it is, its name with the matched letters lit, and
        // where / what it does, dimmer, on the right
        std::vector<Element> lrows;
        for (int r = 0; r < L.list_rows; ++r) {
            const int i = v.scroll + r;
            if (i >= nfound) {
                if (i == 0 && nfound == 0)
                    lrows.push_back(cell_box(list_w, c::base, {span(v.pick_buffers ? "   no shell matches" : "   nothing matches — ↵ makes a window called that", ink(c::overlay0, c::base))}));
                else
                    lrows.push_back(cell_box(list_w, c::base, {}));
                continue;
            }
            const Found& f = found[static_cast<std::size_t>(i)];
            const Target t{Hit::found, i};
            const bool sel = i == v.selected, hv = hov(t);
            const std::uint32_t rb = sel ? c::surface0 : hv ? c::mantle : c::base;
            const char* glyph = "⚡";
            std::uint32_t gc = acc;
            switch (f.kind) {
                case Found::Kind::window: glyph = "▢", gc = c::teal; break;
                case Found::Kind::tab: glyph = "❯", gc = c::green; break;
                case Found::Kind::action: glyph = "⚡", gc = acc; break;
                case Found::Kind::setting: glyph = "✦", gc = c::yellow; break;
                case Found::Kind::machine: glyph = "⇄", gc = c::teal; break;
                case Found::Kind::buffer: glyph = "◫", gc = c::green; break;
            }
            if (!f.glyph.empty()) glyph = f.glyph.c_str(), gc = f.glyph == "○" ? c::overlay1 : c::green;
            std::vector<Element> k;
            k.push_back(span(sel ? "▌" : " ", ink(acc, rb)));
            k.push_back(span(std::string(" ") + glyph + " ", ink(gc, rb, true)));
            const bool shell_row = v.pick_buffers && f.kind == Found::Kind::buffer;
            const int data_w = std::max(0, list_w - 4);  // the selection mark and shell glyph
            int title_w = list_w - 6, process_w = 0, folder_w = 0, status_w = 0, home_w = 0, place_w = 0, created_w = 0;
            if (shell_row && list_w >= 80) {
                title_w = std::clamp(list_w / 7, 10, 20);
                process_w = std::clamp(list_w / 6, 10, 22);
                status_w = std::clamp(list_w / 9, 8, 14);
                home_w = std::clamp(list_w / 9, 8, 16);
                created_w = 8;
                folder_w = std::max(0, data_w - title_w - process_w - status_w - home_w - created_w - 5);
            } else if (shell_row && list_w >= 60) {
                title_w = std::clamp(list_w / 7, 10, 16);
                process_w = std::clamp(list_w / 6, 10, 16);
                place_w = std::clamp(list_w / 6, 10, 18);
                created_w = 8;
                folder_w = std::max(0, data_w - title_w - process_w - place_w - created_w - 4);
            } else if (shell_row) {  // the narrow row gives the selected shell's details the space
                const int usable = std::max(0, data_w - 3);
                title_w = usable / 4;
                process_w = usable / 4;
                place_w = usable / 4;
                folder_w = usable - title_w - process_w - place_w;
            }
            const int detail_w = shell_row ? 0 : std::min(text_width(f.detail), std::max(0, list_w / 2 - 2));
            if (!shell_row) title_w = list_w - 6 - detail_w - 2;
            const std::string title = fit(f.title, title_w);
            std::vector<Element> title_parts;
            std::string run;
            bool lit = false;
            const auto flush = [&] {
                if (!run.empty())
                    title_parts.push_back(span(std::exchange(run, {}), lit ? ink(acc, rb, true).with_underline() : ink(sel ? c::text : c::subtext1, rb, sel)));
            };
            for (std::size_t b = 0; b < title.size(); ++b) {
                const bool h = std::ranges::find(f.hits, static_cast<std::uint16_t>(b)) != f.hits.end();
                const bool cont = (static_cast<unsigned char>(title[b]) & 0xc0) == 0x80;
                if (!cont && h != lit) {
                    flush();
                    lit = h;
                }
                run += title[b];
            }
            flush();
            if (shell_row) {
                k.push_back(cell_box(title_w, rb, std::move(title_parts)));
                k.push_back(span(" ", ink(c::text, rb)));
                k.push_back(cell_box(process_w, rb, {span(fit(f.shell.process, process_w), ink(f.glyph == "●" ? c::yellow : c::subtext0, rb))}));
                k.push_back(span(" ", ink(c::text, rb)));
                k.push_back(cell_box(folder_w, rb, {span(fit_path(f.shell.folder, folder_w), ink(c::blue, rb))}));
                k.push_back(span(" ", ink(c::text, rb)));
                const std::string created = created_label(f.shell.created_ms, v.now_ms);
                if (list_w >= 80) {
                    std::string status = f.shell.status;
                    if (status.starts_with("shown in ")) status = "in " + status.substr(9);
                    const std::uint32_t sc = f.shell.status == "here" ? c::green : c::overlay0;
                    k.push_back(cell_box(status_w, rb, {span(fit(status, status_w), ink(sc, rb))}));
                    k.push_back(span(" ", ink(c::text, rb)));
                    k.push_back(cell_box(home_w, rb, {span(fit(f.shell.home, home_w), ink(c::overlay0, rb))}));
                    k.push_back(span(" ", ink(c::text, rb)));
                    k.push_back(cell_box(created_w, rb, {span(fit(created, created_w), ink(c::overlay0, rb))}));
                } else if (list_w >= 60) {
                    const std::string place = f.shell.home.empty() ? f.shell.status : f.shell.status + " · " + f.shell.home;
                    k.push_back(cell_box(place_w, rb, {span(fit(place, place_w), ink(c::overlay0, rb))}));
                    k.push_back(span(" ", ink(c::text, rb)));
                    k.push_back(cell_box(created_w, rb, {span(fit(created, created_w), ink(c::overlay0, rb))}));
                } else {
                    const std::string place = created + " · " + (f.shell.home.empty() ? f.shell.status : f.shell.home);
                    k.push_back(cell_box(place_w, rb, {span(fit(place, place_w), ink(c::overlay0, rb))}));
                }
            } else {
                for (Element& part : title_parts) k.push_back(std::move(part));
                k.push_back(spacer(rb));
                if (detail_w > 0) k.push_back(span(fit(f.detail, detail_w) + " ", ink(c::overlay0, rb)));
            }
            lrows.push_back(cell_box(list_w, rb, std::move(k), t));
        }
        Element list_col = vstack().width(m::Dimension::fixed(list_w)).bg(col(c::base))(std::move(lrows));
        if (L.preview_above) {
            std::vector<Element> top_rows;
            for (int y = 1; y < L.list_y; ++y) top_rows.push_back(cell_box(list_w, c::base, {span(" ", ink(c::base, c::base))}));
            Element top = vstack().width(m::Dimension::fixed(list_w)).bg(col(c::base))(std::move(top_rows));
            body = vstack().grow(1).bg(col(c::base))(std::move(top), std::move(list_col), spacer(c::base));
        } else if (L.stacked) {
            body = vstack().grow(1).bg(col(c::base))(std::move(list_col), spacer(c::base));
        } else {
            body = hstack().grow(1).bg(col(c::base))(std::move(list_col), spacer(c::base));
        }
    } else {
        const int name_w = std::clamp(list_w / 5, list_w < 50 ? 6 : 8, 18), act_w = std::clamp(list_w / 4, 8, 26), age_w = 5;
        const int created_w = list_w >= 60 ? 8 : 0, created_gap = created_w ? 1 : 0;

        std::vector<Element> lrows;
        for (int r = 0; r < L.list_rows; ++r) {
            const int i = v.scroll + r;
            if (i > n) {
                lrows.push_back(cell_box(list_w, c::base, {}));
                continue;
            }
            const bool sel = i == v.selected;
            std::vector<Element> k;
            if (i == n && v.pick_buffers) {  // (showing a shell here: no new window to make)
                lrows.push_back(cell_box(list_w, c::base, {}));
                continue;
            }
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
            if (it.machine >= 0 && it.remote >= 0) {  // a window over there, under its machine
                const Machine& mc = machines[static_cast<std::size_t>(it.machine)];
                const RemoteWin& rw = mc.windows[static_cast<std::size_t>(it.remote)];
                const bool last = it.remote + 1 == static_cast<int>(mc.windows.size());
                const Target t{Hit::row, i};
                const bool hv = hov(t);
                const std::uint32_t rb = sel ? c::surface0 : hv ? c::mantle : c::base;
                std::vector<Element> k;
                k.push_back(span(sel ? "▌" : " ", ink(acc, rb)));
                k.push_back(span(last ? "   ╰ " : "   │ ", ink(c::surface2, rb)));
                k.push_back(span("▢ ", ink(c::teal, rb)));
                const std::string name = fit(rw.name, list_w / 3);
                k.push_back(span(name, ink(sel || hv ? c::text : c::subtext1, rb, sel)));
                k.push_back(span("  " + fit(rw.detail, std::max(0, list_w - text_width(name) - 14)), ink(c::overlay0, rb)));
                k.push_back(spacer(rb));
                lrows.push_back(cell_box(list_w, rb, std::move(k), t));
                continue;
            }
            if (it.machine >= 0) {
                const Machine& mc = machines[static_cast<std::size_t>(it.machine)];
                const Target t{Hit::row, i}, cl{Hit::row_close, i};
                const bool hv = hov(t) || hov(cl);
                const std::uint32_t rb = sel ? c::surface0 : hv ? c::mantle : c::base;
                std::vector<Element> k;
                if (v.mode == PanelMode::confirm_close && v.target == i) {
                    const Target yes{Hit::confirm_yes, i}, no{Hit::confirm_no, i};
                    k.push_back(span("▌", ink(c::red, c::surface0)));
                    k.push_back(span(" Forget " + mc.host + "?  ", ink(c::red, c::surface0, true)));
                    k.push_back(button("Forget", c::red, yes, hov(yes)));
                    k.push_back(span(" ", ink(c::text, c::surface0)));
                    k.push_back(button("Keep", c::text, no, hov(no)));
                    k.push_back(spacer(c::surface0));
                    lrows.push_back(cell_box(list_w, c::surface0, std::move(k)));
                    continue;
                }
                k.push_back(span(sel ? "▌" : " ", ink(acc, rb)));
                k.push_back(span(" ⇄ ", ink(c::teal, rb, true)));
                const std::string host = fit(mc.host, list_w / 2);
                k.push_back(span(host, ink(sel || hv ? c::text : c::subtext1, rb, true)));
                // what we know of it: still asking, unreachable, or how many windows
                std::string about = mc.status;
                if (about.empty()) about = std::to_string(mc.windows.size()) + (mc.windows.size() == 1 ? " window" : " windows");
                about += " · " + mc.when;
                const std::uint32_t ac = mc.status == "unreachable" ? c::red : mc.status.empty() ? c::overlay0 : c::yellow;
                k.push_back(span("  " + fit(about, std::max(0, list_w - text_width(host) - 14)), ink(ac, rb)));
                k.push_back(spacer(rb));
                if (sel || hv) k.push_back(span(" ✕ ", ink(hov(cl) ? c::crust : c::red, hov(cl) ? c::red : rb, true), cl));
                else k.push_back(span("   ", ink(c::text, rb)));
                k.push_back(span("   ", ink(c::text, rb)));
                lrows.push_back(cell_box(list_w, rb, std::move(k), t));
                continue;
            }
            const auto& w = ws.list[static_cast<std::size_t>(it.window)];
            const bool this_window = w.id == v.current_window;
            const Target t{Hit::row, i};
            const Target rn{Hit::row_rename, i}, cl{Hit::row_close, i};
            const bool hv = hov(t) || hov(rn) || hov(cl);
            const std::uint32_t rb = sel ? c::surface0 : hv ? c::mantle : c::base;
            // a shell, as this window knows it: its name, and whether it's busy
            const auto shell_named = [&](std::uint32_t id, bool& running) -> std::string {
                for (const auto& b : w.buffers)
                    if (b.id == id) return running = b.running, b.label;
                for (const auto& x : w.tabs)
                    if (x.id == id) return running = x.running, x.label;
                return "shell";
            };
            // ✕ on a frame / a hidden shell, asked: what would end, and the choices
            const auto shell_confirm = [&](const std::string& what, bool can_keep) {
                const Target yes{Hit::confirm_yes, i}, kp{Hit::confirm_keep, i}, no{Hit::confirm_no, i};
                k.push_back(span("▌", ink(c::red, c::surface0)));
                k.push_back(span(" End ", ink(c::red, c::surface0, true)));
                k.push_back(span(fit(what, name_w + 8), ink(c::text, c::surface0, true)));
                k.push_back(span("?  ", ink(c::red, c::surface0, true)));
                k.push_back(button("End it", c::red, yes, hov(yes)));
                k.push_back(span(" ", ink(c::text, c::surface0)));
                if (can_keep) {
                    k.push_back(button("Keep running", c::green, kp, hov(kp)));
                    k.push_back(span(" ", ink(c::text, c::surface0)));
                }
                k.push_back(button("Cancel", c::text, no, hov(no)));
                k.push_back(spacer(c::surface0));
                lrows.push_back(cell_box(list_w, c::surface0, std::move(k)));
            };
            // the end of a frame / shell row: "here" (pick mode), else its ✕ when hovered or selected
            const auto row_end = [&](std::uint32_t id) {
                if (v.pick_buffers) {
                    k.push_back(span(id == v.here_shell ? " here " : "      ", ink(c::overlay0, rb)));
                    return;
                }
                if (this_window && (sel || hv)) k.push_back(span(" ✕ ", ink(hov(cl) ? c::crust : c::red, hov(cl) ? c::red : rb, true), cl));
                else k.push_back(span("   ", ink(c::text, rb)));
                k.push_back(span(" ", ink(c::text, rb)));
            };
            // the tree goes on past a tab while the window has more rows (tabs, or
            // its hidden shells, listed last): the connectors say what's under what
            const auto more_after = [&](int from) {
                for (int j = from + 1; j < n; ++j) {
                    const Item& o = items[static_cast<std::size_t>(j)];
                    if (o.window != it.window || o.machine >= 0) return false;
                    if (o.is_tab() || o.is_shell()) return true;
                }
                return false;
            };
            if (it.is_frame()) {  // a frame of a split tab: the shell it shows
                const auto& tb = w.tabs[static_cast<std::size_t>(it.tab)];
                const bool last = it.frame + 1 == static_cast<int>(tb.frames.size());
                const bool keys_here = it.frame == tb.focus_frame;
                bool running = false;
                const std::string name = shell_named(tb.frames[static_cast<std::size_t>(it.frame)], running);
                int views = 0;
                for (const auto f : tb.frames) views += f == tb.frames[static_cast<std::size_t>(it.frame)];
                if (v.mode == PanelMode::confirm_close && v.target == i) {
                    shell_confirm(name, true);
                    continue;
                }
                // under its tab: "frame 2  tests" -- the word says what the row is
                int tab_row = i;
                while (tab_row > 0 && !items[static_cast<std::size_t>(tab_row)].is_tab()) --tab_row;
                k.push_back(span(sel ? "▌" : " ", ink(acc, rb)));
                k.push_back(span(more_after(tab_row) ? "   │   " : "       ", ink(c::surface2, rb)));
                k.push_back(span(last ? "╰ " : "├ ", ink(c::surface2, rb)));
                k.push_back(span("frame " + std::to_string(it.frame + 1) + "  ", ink(keys_here ? acc : c::overlay1, rb, keys_here)));
                k.push_back(span(fit(name, name_w), ink(keys_here ? c::text : c::subtext1, rb, keys_here)));
                std::string note = running ? "  ● running" : "";
                if (views > 1) note += "  · same shell as another frame";
                if (keys_here) note += "  · has the keys";
                k.push_back(span(fit(note, std::max(0, list_w - name_w - 26)), ink(running ? c::green : c::overlay0, rb)));
                k.push_back(spacer(rb));
                row_end(tb.frames[static_cast<std::size_t>(it.frame)]);
                lrows.push_back(cell_box(list_w, rb, std::move(k), t));
                continue;
            }
            if (it.is_shell()) {  // a hidden shell: running, in no frame -- ↵ shows it here
                const auto& b = w.buffers[static_cast<std::size_t>(it.shell)];
                if (v.mode == PanelMode::confirm_close && v.target == i) {
                    shell_confirm(b.label, false);
                    continue;
                }
                // in the window's tree, after its tabs, in the tabs' columns:
                // "○  zero   hidden shell   ~/Projects/zero   30s" -- no number (it's
                // not a tab), a hollow mark (no frame shows it), and its kind
                k.push_back(span(sel ? "▌" : " ", ink(acc, rb)));
                k.push_back(span(more_after(i) ? "   ├ " : "   ╰ ", ink(c::surface2, rb)));
                k.push_back(span("○ ", ink(c::yellow, rb, true)));
                k.push_back(cell_box(name_w + 1, rb, {span(fit(b.label, name_w), ink(c::subtext1, rb))}));
                const std::string kind = b.running ? "● hidden shell, running" : "hidden shell";
                k.push_back(cell_box(act_w + 1, rb, {span(fit(kind, act_w), ink(c::yellow, rb))}));
                const int cwd_w = std::max(0, list_w - (7 + 3 + name_w + 1 + act_w + 1) - 2 - 5 - 1 - created_w - created_gap - 7);
                if (cwd_w >= 8) k.push_back(cell_box(cwd_w + 2, rb, {span(fit_path(pretty_cwd(b.cwd), cwd_w), ink(c::blue, rb))}));
                k.push_back(cell_box(5, rb, {spacer(rb), span(created_w ? ago(b.active_ms, v.now_ms) : compact_created(b.created_ms, v.now_ms), ink(c::overlay0, rb))}));
                if (created_w) {
                    k.push_back(span(" ", ink(c::text, rb)));
                    k.push_back(cell_box(created_w, rb, {span(created_label(b.created_ms, v.now_ms), ink(c::overlay0, rb))}));
                }
                k.push_back(spacer(rb));
                row_end(b.id);
                lrows.push_back(cell_box(list_w, rb, std::move(k), t));
                continue;
            }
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
                if (is_tab && tab->ends > 0 && w.tabs.size() > 1) {
                    const Target kp{Hit::confirm_keep, i};
                    k.push_back(button("Keep running", c::green, kp, hov(kp)));
                    k.push_back(span(" ", ink(c::text, c::surface0)));
                }
                k.push_back(button(is_tab ? "Cancel" : "Keep", c::text, no, hov(no)));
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
                int hidden_n = 0;
                for (const auto& b : w.buffers) hidden_n += b.shown == 0;
                std::string info = "  window · " + std::to_string(w.tabs.size()) + (w.tabs.size() == 1 ? " tab" : " tabs");
                if (hidden_n) info += " · " + std::to_string(hidden_n) + (hidden_n == 1 ? " hidden shell" : " hidden shells");
                info += this_window ? " · this window" : shown ? " · open elsewhere" : "";
                k.push_back(span(fit(info, std::max(0, list_w - name_w - 6 - tools_w)), ink(c::overlay1, rb)));
                k.push_back(spacer(rb));
            } else {
                const bool last = !more_after(i);
                const bool cur = this_window && tab->id == v.current_tab;
                // when it's tight, the folder matters more than the status -- but a
                // folder cut to a few letters says nothing: then the status takes it
                bool show_act = list_w - (7 + 3 + name_w + 1 + act_w + 1) - 2 - age_w - 1 - created_w - created_gap - tools_w >= 12;
                int cwd_w = std::max(0, list_w - (7 + 3 + name_w + 1 + (show_act ? act_w + 1 : 0)) - 2 - age_w - 1 - created_w - created_gap - tools_w);
                int my_act_w = act_w;
                if (cwd_w < 8) {
                    show_act = true;
                    my_act_w = std::max(4, list_w - (7 + 3 + name_w + 1) - 1 - age_w - 1 - created_w - created_gap - tools_w);
                    cwd_w = -2;
                }
                // a running command: how long so far; otherwise when it last spoke
                const bool timing = tab->running && tab->started_ms > 0 && v.now_ms > tab->started_ms;
                const std::string age = timing ? took(v.now_ms - tab->started_ms) : ago(tab->active_ms, v.now_ms);
                k.push_back(span(last ? "   ╰ " : "   │ ", ink(c::surface2, rb)));
                k.push_back(span(std::to_string(it.tab + 1) + " ", ink(cur ? acc : c::overlay0, rb, true)));
                k.push_back(cell_box(name_w + 1, rb, {span(fit(tab->label, name_w), ink(cur ? c::green : c::text, rb, cur))}));
                if (show_act) {
                    const Status st = status_of(*tab);
                    k.push_back(cell_box(my_act_w + 1, rb,
                                         {span(st.glyph + " ", ink(st.fg, rb, true)),
                                          span(fit(st.text, my_act_w - text_width(st.glyph) - 1), ink(st.fg == c::overlay1 ? c::overlay1 : c::subtext1, rb))}));
                }
                if (cwd_w >= 0) k.push_back(cell_box(cwd_w + 2, rb, {span(fit_path(pretty_cwd(tab->cwd), cwd_w), ink(c::blue, rb))}));
                k.push_back(cell_box(age_w, rb, {spacer(rb), span(created_w ? age : compact_created(tab->created_ms, v.now_ms), ink(timing ? c::yellow : c::overlay0, rb))}));
                if (created_w) {
                    k.push_back(span(" ", ink(c::text, rb)));
                    k.push_back(cell_box(created_w, rb, {span(created_label(tab->created_ms, v.now_ms), ink(c::overlay0, rb))}));
                }
                k.push_back(spacer(rb));
            }
            if (v.pick_buffers) {  // ⌃B b: no ✎ ✕ here -- "here" on the shell this frame shows
                const bool here_tab = is_tab && (tab->focus_shell ? tab->focus_shell : tab->id) == v.here_shell;
                k.push_back(span(here_tab ? " here " : "      ", ink(c::overlay0, rb)));
            } else if (tools) {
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

        // the preview is painted onto the canvas afterwards (paint_preview)
        if (L.preview_above) {
            std::vector<Element> top_rows;
            for (int y = 1; y < L.list_y; ++y)
                top_rows.push_back(cell_box(list_w, c::base, {span(" ", ink(c::base, c::base))}));
            Element top = vstack().width(m::Dimension::fixed(list_w)).bg(col(c::base))(std::move(top_rows));
            body = vstack().grow(1).bg(col(c::base))(std::move(top), std::move(list_col), spacer(c::base));
        } else if (L.stacked) {
            body = vstack().grow(1).bg(col(c::base))(std::move(list_col), spacer(c::base));
        } else {
            body = hstack().grow(1).bg(col(c::base))(std::move(list_col), spacer(c::base));
        }
    }

    // ── footer: buttons on the left, hints on the right
    std::vector<Element> foot;
    {
        struct B {
            std::string label, mid, icon;  // as wide as it fits: "◆ Settings", "✦ Set", "✦"
            Hit h;
            std::uint32_t accent;
        };
        const bool keys_open = v.mode == PanelMode::keys, set_open = v.mode == PanelMode::settings || v.mode == PanelMode::themes;
        // (symbols every coding font has, one cell each: no fallback font, no gaps)
        // each button says its key first: what you can click, you can type
        const B buttons[] = {{"c Tab", "c Tab", "c", Hit::btn_new, c::green},
                             {"w Window", "w Win", "w", Hit::btn_window, c::teal},
                             {"r Rename", "r Name", "r", Hit::btn_rename, c::blue},
                             {"d Detach", "d Detach", "d", Hit::btn_detach, c::peach},
                             {keys_open ? "? Windows" : "? Keys", keys_open ? "? List" : "? Keys", "?", Hit::btn_keys, c::lavender},
                             {set_open ? "o Windows" : "o Settings", set_open ? "o List" : "o Set", "o", Hit::btn_settings, c::yellow}};
        const auto width_of = [&](auto pick) {
            int w = 0;
            for (const auto& b : buttons) w += text_width(pick(b)) + 3;
            return w;
        };
        const auto full = [](const B& b) -> const std::string& { return b.label; };
        const auto mid = [](const B& b) -> const std::string& { return b.mid; };
        // the keys for what's selected, as chips: "↵ open  ⌃Z zoom  x close".
        // Always shown (they're how you use the panel); the buttons take what's left
        using KeyHint = std::pair<std::string, std::string>;  // key, what it does
        const Item* sel_it = !search && v.selected >= 0 && v.selected < n ? &items[static_cast<std::size_t>(v.selected)] : nullptr;
        const bool mine = sel_it && sel_it->window >= 0 && ws.list[static_cast<std::size_t>(sel_it->window)].id == v.current_window;
        std::vector<KeyHint> hints;
        if (v.mode == PanelMode::keys) hints = {{"esc", "back"}};
        else if (search && v.pick_buffers) hints = {{"↑↓", "pick"}, {"↵", "show here"}, {"⌃V", "beside"}, {"⌃S", "below"}, {"esc", "close"}};
        else if (search) hints = {{"↑↓", "pick"}, {"↵", "go"}, {"esc", "back"}};
        else if (v.mode == PanelMode::settings) hints = {{"↑↓", "setting"}, {"←→", "change"}, {"⇥", "section"}, {"⌫", "default"}, {"esc", "back"}};
        else if (v.mode == PanelMode::themes) hints = {{"type", "filter"}, {"↑↓", "try"}, {"↵", "keep"}, {"esc", "back"}};
        else if (zoom && v.zoom_parent) hints = {{"←→", "flip"}, {"↵", "open"}, {"⌃Z", "all tabs"}};
        else if (zoom) hints = {{"←→", "flip"}, {"↵", "open"}, {"⌃Z", "back"}};
        else if (sel_it && sel_it->is_frame())
            hints = mine ? std::vector<KeyHint>{{"↵", "go to frame"}, {"⌃V", "beside"}, {"x", "close frame"}, {"esc", "close"}}
                         : std::vector<KeyHint>{{"↵", "go to frame"}, {"esc", "close"}};
        else if (sel_it && sel_it->is_shell())
            hints = mine ? std::vector<KeyHint>{{"↵", "show here"}, {"⌃V", "beside"}, {"x", "end shell"}, {"esc", "close"}}
                         : std::vector<KeyHint>{{"↵", "show here"}, {"esc", "close"}};
        else if (sel_it && sel_it->is_tab())
            hints = v.stage ? std::vector<KeyHint>{{"↵", "open tab"}, {"x", "close tab"}, {"/", "find"}, {"esc", "close"}}
                            : std::vector<KeyHint>{{"↵", "open tab"}, {"⌃Z", "zoom"}, {"x", "close tab"}, {"/", "find"}, {"esc", "close"}};
        else if (sel_it && sel_it->is_window())
            hints = v.stage ? std::vector<KeyHint>{{"↵", "open window"}, {"x", "close window"}, {"/", "find"}, {"esc", "close"}}
                            : std::vector<KeyHint>{{"↵", "open window"}, {"⌃Z", "its tabs"}, {"x", "close window"}, {"/", "find"}, {"esc", "close"}};
        else hints = {{"↵", "open"}, {"/", "find"}, {"esc", "close"}};
        // drop words, then whole hints, until they fit the width they're given
        const auto hints_w = [&](bool words) {
            int w = 0;
            for (const auto& [kk, what] : hints) w += text_width(kk) + 2 + (words ? 1 + text_width(what) : 0) + 2;
            return w;
        };
        bool words = true;
        const int action_floor = v.stage && !v.pick_buffers
                                     ? (inner_w >= width_of(mid) + 16 ? width_of(mid) : width_of([](const B& b) -> const std::string& { return b.icon; }))
                                     : 0;
        const auto crowded = [&] {
            return hints_w(words) > inner_w - 4 || (action_floor > 0 && inner_w - hints_w(words) - 2 < action_floor);
        };
        while (!hints.empty() && crowded()) {
            if (words) words = false;
            else if (action_floor > 0 && hints.size() > 2) hints.erase(hints.end() - 2);  // keep open and close
            else if (hints_w(words) > inner_w - 4 && hints.size() > 1) hints.erase(hints.end() - 2);
            else break;
        }
        const int room = inner_w - hints_w(words) - 2;
        const int tier = width_of(full) <= room ? 0 : width_of(mid) <= room ? 1 : 2;
        int used = 0;
        for (const auto& b : buttons) {
            if (v.pick_buffers) break;  // (showing a shell here: the keys are what matter)
            const Target t{b.h, -1};
            const std::string& label = tier == 0 ? b.label : tier == 1 ? b.mid : b.icon;
            if (used + text_width(label) + 3 > room) break;  // (the keys first: buttons only where they fit)
            foot.push_back(foot_button(label, t, hov(t)));
            foot.push_back(span(" ", ink(c::text, c::base)));
            used += text_width(label) + 3;
        }
        foot.push_back(spacer(c::base));
        for (const auto& [kk, what] : hints) {
            foot.push_back(span(" " + kk + " ", ink(c::text, c::surface1, true)));
            if (words) foot.push_back(span(" " + what, ink(c::subtext0, c::base)));
            foot.push_back(span("  ", ink(c::text, c::base)));
        }
    }

    const Element root = vstack()
                             .width(m::Dimension::fixed(W))
                             .height(m::Dimension::fixed(H))
                             .bg(col(c::base))
                             .border(m::BorderStyle::Round, col(c::surface2))(
                                 std::move(body), hstack().bg(col(c::base))(std::move(foot)));
    Canvas cv = raster(root, W, H, c::text, c::base);

    // ── the keys screen's splash: the website's logo, its tagline
    if (v.mode == PanelMode::keys) {
        const KeysPlan plan = keys_plan(inner_w, rows);
        if (plan.logo > 0) {
            const int ly = 1 + 1;  // under the border, a row of air
            paint_logo(cv, 1, inner_w, ly, plan.logo, v.shine, acc, acc2);
            const std::string tag = "terminal tabs that survive · scrollback that stays yours";
            const int ty = ly + (plan.logo == 2 ? 8 : 5);
            const int tw = text_width(tag);
            if (tw <= inner_w - 2) {
                const int tx0 = 1 + (inner_w - tw) / 2;
                cv.text(tx0, ty, tag, Style{c::subtext0, c::base});
                const int dot = tx0 + text_width("terminal tabs that survive ");
                cv.text(dot, ty, "·", Style{acc, c::base, true});
            }
        }
    }

    // ── title and the close button, set into the top border
    int tx = cv.text(2, 0, " zero ", Style{c::crust, acc, true});
    cv.tint_bg(2, 0, tx - 2, acc, acc2);
    tx = cv.text(tx, 0,
                 v.mode == PanelMode::keys       ? " keys & mouse "
                 : v.mode == PanelMode::settings ? " settings "
                 : v.mode == PanelMode::themes   ? " themes "
                 : v.pick_buffers                ? " shells "
                 : search                        ? " find "
                                                 : " windows ",
                 Style{c::subtext1, c::base, true});
    const int nw_ = static_cast<int>(ws.list.size());
    const std::string info = " " + std::to_string(nw_) + (nw_ == 1 ? " window" : " windows") + " · " + std::to_string(ntabs) +
                             (ntabs == 1 ? " tab " : " tabs ");
    const bool show_info = W >= 92;
    {
        // the search field, in the title: always there to click
        const Target st{Hit::search, -1};
        const int fx0 = tx + 1;
        const int room = W - 2 - 5 - (show_info ? text_width(info) : 0) - 2 - fx0;
        const int field_w = std::min(std::clamp(W / 3, 18, 44), room);
        if (field_w >= 16) {
            const bool h = hov(st);
            const std::uint32_t fb = search ? c::surface0 : h ? c::surface0 : c::mantle;
            cv.fill(fx0, 0, field_w, Style{c::text, fb}, st);
            int x = cv.text(fx0, 0, " ⌕ ", Style{search ? acc : c::overlay1, fb, true}, st);
            if (search) {
                x = cv.text(x, 0, fit(v.input, field_w - 5), Style{c::text, fb, true}, st, fx0 + field_w - 1);
                cv.text(x, 0, "▏", Style{acc, fb}, st);
                if (v.input.empty() && v.pick_buffers)  // what it's for, until you type
                    cv.text(x + 1, 0, "show shell here", Style{c::overlay0, fb}, st, fx0 + field_w - 1);
            } else {
                cv.text(x, 0, v.pick_buffers ? "show shell here" : "find anything", Style{c::overlay0, fb}, st, fx0 + field_w - 3);
                cv.text(fx0 + field_w - 2, 0, "/", Style{c::overlay1, fb, true}, st);
            }
        }
    }
    {
        const Target close{Hit::btn_close, -1};
        const int cw = 5;
        if (show_info) cv.text(W - 2 - cw - text_width(info), 0, info, Style{c::overlay1, c::base});
        cv.text(W - 2 - cw, 0, "  ✕  ", Style{hov(close) ? c::crust : c::overlay1, hov(close) ? c::red : c::base, true}, close);
    }
    if (v.mode != PanelMode::keys && v.mode != PanelMode::settings && v.mode != PanelMode::themes) {
        // scroll hints on the list's right edge
        if (!zoom) {
            const int total = search ? nfound : n + 1;
            if (v.scroll > 0) cv.text(list_w - 1, 1, "▲", Style{c::overlay0, c::base});
            if (v.scroll + L.list_rows < total) cv.text(list_w - 1, L.list_rows, "▼", Style{c::overlay0, c::base});
        }
        if (L.pv_w > 0) {
            // the separator, then the live screen of what's selected
            if (L.stacked) {
                const int separator = L.preview_above ? L.pv_y + L.pv_h : L.pv_y - 1;
                for (int x = 1; x < W - 1; ++x) cv.text(x, separator, "─", Style{c::surface0, c::base});
            } else if (!zoom)
                for (int y = 1; y < H - 2; ++y) cv.text(1 + list_w, y, "│", Style{c::surface0, c::base});
            if (search && show == -2 && picked && picked->kind == Found::Kind::buffer) {
                paint_shell_preview(cv, L, ws, *picked, v.here, v.here_shell);
            } else if (search && show == -2) {
                // an action or a setting: say what ↵ will do
                if (picked) {
                    cv.text(L.pv_x, L.pv_y, picked->title, Style{c::lavender, c::base, true}, {}, L.pv_x + L.pv_w);
                    // what it does, wrapped to the box
                    std::string about = picked->about.empty() ? picked->detail : picked->about;
                    int y = L.pv_y + 2;
                    while (!about.empty() && y < L.pv_y + L.pv_h - 2) {
                        std::string line = fit(about, L.pv_w);
                        if (text_width(about) > L.pv_w) {
                            line = line.substr(0, line.size() - 3);  // drop the ellipsis
                            if (const auto sp = line.rfind(' '); sp != line.npos && sp > 8) line.resize(sp);
                        }
                        cv.text(L.pv_x, y++, line, Style{c::subtext0, c::base}, {}, L.pv_x + L.pv_w);
                        about.erase(0, line.size());
                        while (!about.empty() && about.front() == ' ') about.erase(0, 1);
                    }
                    cv.text(L.pv_x, y + 1, "↵  to do it", Style{c::overlay0, c::base}, {}, L.pv_x + L.pv_w);
                } else if (!v.input.empty()) {
                    cv.text(L.pv_x, L.pv_y, "＋ a new window named “" + std::string(v.input) + "”", Style{c::green, c::base, true}, {},
                            L.pv_x + L.pv_w);
                    cv.text(L.pv_x, L.pv_y + 2, "↵  to open it", Style{c::overlay0, c::base}, {}, L.pv_x + L.pv_w);
                }
            } else {
                paint_preview(cv, L, ws, items, show, v.now_ms, zoom);
                cv.hit_rect(L.pv_x, L.pv_y + 1, L.pv_w, L.pv_h - 1, Target{Hit::preview, show});
            }
        }
    }
    return cv;
}

// ── the stage ─────────────────────────────────────────────────────────────
//
// Staged, the menu shows the tab you're on in the list the way it really
// is: its screen across the whole window, real size, in its own colours on
// the terminal's. The list floats over the bottom as a card with a shadow,
// and a shared pill at the top says what you're looking at. Zoom keeps that
// same menu card while giving the screen the full window.

CardRect stage_card(int width, int height, int items, bool compact, bool full_width) {
    CardRect r;
    r.w = full_width ? width : std::min(width, std::clamp(width * 7 / 10, 72, 100));
    const int want = items + 1 + 3;  // its rows, the "new window" row, borders and buttons
    // as tall as it needs, up to 60% of the window (35% while a window's cards show above it)
    const int cap = compact && height >= 20 ? height * 35 / 100 : height * 60 / 100;
    r.h = std::min(height - 1, std::clamp(want, 7, std::max(7, cap)));
    r.x = (width - r.w) / 2;
    r.y = std::max(0, height - r.h - 1);  // a row of the stage under it, for the shadow
    return r;
}

namespace {

/// A tab's screen as it is: row 0 at the top (cropped around the cursor
/// when it's taller than the stage), the terminal's default colours left as
/// its own, the cursor where the program has it.
void paint_screen(Canvas& cv, const proto::ScreenShot& shot, int W, int H) {
    constexpr std::uint32_t D = proto::kDefaultColor;
    for (int y = 0; y < H; ++y) cv.fill(0, y, W, Style{D, D});
    const int cols = shot.cols ? shot.cols : W;
    if (cols < W)  // the tab is narrower than this window: what's past its edge is nothing
        for (int y = 0; y < H; ++y) {
            cv.fill(cols, y, W - cols, Style{c::surface0, c::crust});
            cv.text(cols, y, "▏", Style{c::surface0, c::crust});
        }
    const int R = static_cast<int>(shot.rows.size());
    int top = 0;
    if (R > H) top = shot.cursor ? std::clamp(static_cast<int>(shot.cursor_row) - H * 2 / 3, 0, R - H) : R - H;
    int left = 0;
    if (cols > W && shot.cursor && shot.cursor_col >= W - 2) left = std::min(static_cast<int>(shot.cursor_col) - W * 2 / 3, cols - W);
    left = std::max(left, 0);
    for (int r = 0; r < std::min(H, R - top); ++r) {
        int col = 0;
        for (const auto& run : shot.rows[static_cast<std::size_t>(top + r)]) {
            std::uint32_t fg = run.fg, bg = run.bg;
            if (run.attr & proto::run_reverse) {
                std::swap(fg, bg);
                if (fg == D) fg = c::base;
                if (bg == D) bg = c::text;
            }
            if (run.attr & proto::run_dim) fg = blend(fg == D ? c::text : fg, bg == D ? c::base : bg, 0.45f);
            const Style st{fg, bg, (run.attr & proto::run_bold) != 0, false, (run.attr & proto::run_italic) != 0,
                           (run.attr & proto::run_underline) != 0};
            for (std::size_t i = 0; i < run.text.size();) {
                char32_t cp;
                const std::size_t len = next_cp(run.text, i, cp);
                const int cw = std::max(1, text_width(run.text.substr(i, len)));
                i += len;
                const int x = col - left;
                col += cw;
                if (x >= 0 && x + cw <= std::min(W, cols)) cv.put(x, r, cp, cw, st);
            }
        }
    }
    if (shot.cursor) {
        const int cy = static_cast<int>(shot.cursor_row) - top, cx = static_cast<int>(shot.cursor_col) - left;
        if (cy >= 0 && cy < H && cx >= 0 && cx < W) {
            const char32_t under = cv.cp_at(cx, cy);
            cv.put(cx, cy, under ? under : U' ', 1, Style{c::crust, acc, false});
        }
    }
}

/// A box with a rounded border, for what has no screen to show.
void box(Canvas& cv, int x, int y, int w, int h) {
    for (int r = y; r < y + h; ++r) cv.fill(x, r, w, Style{c::text, c::base});
    const Style b{c::surface2, c::base};
    for (int k = x + 1; k < x + w - 1; ++k) {
        cv.text(k, y, "─", b);
        cv.text(k, y + h - 1, "─", b);
    }
    for (int r = y + 1; r < y + h - 1; ++r) {
        cv.text(x, r, "│", b);
        cv.text(x + w - 1, r, "│", b);
    }
    cv.text(x, y, "╭", b);
    cv.text(x + w - 1, y, "╮", b);
    cv.text(x, y + h - 1, "╰", b);
    cv.text(x + w - 1, y + h - 1, "╯", b);
}

}  // namespace

// ── zoomed ─────────────────────────────────────────────────────────────────────
//
//      ⚡ 2/5  work › api  ◌ cargo build 42s  ● live  120×40     (the header pill)
//  ‹                                                          ›   (handles)
//          the tab, across the whole window, at its real size
//        work  1 zero   2 api ◌   3 logs │ far  1 db │ ↵ open  esc back   (the dock)
//
// Always the whole window, whatever the menu was: you're looking at a tab,
// not a thumbnail of one. The dock along the bottom is every tab of every
// window; hovering a chip peeks at it, a click flips to it, ↵ goes there.

namespace {

// ── zoomed on a window ──────────────────────────────────────────────────────────────
//
//               ⚡ work · 3 tabs · ● 1 live  ‹ 1/2 ›            (the header pill)
//   ╭ 1 zero ───────────── ✓ ╮  ╭ 2 api ───────── ◌ cargo ╮
//   │ $ make                    │  │    Compiling api …          │   (every tab, big: the
//   │ $ █                       │  │    Building [===>      ]   │    one the keys are on
//   ╰ ~/…/zero              now ╯  ╰ ~/…/api           ● live ╯    lifted, in the accent)
//        ←→↑↓ move  ⌃Z closer  ↵ open  ⇥ next window  esc back       (the hints)
//
// The window's exposé, across the whole window: the arrow keys walk the
// cards the way they're laid out, Ctrl+Z looks closer at one (the tab,
// full size; esc comes back here), ↵ opens it.

Canvas window_zoomed(const PanelView& v, int W, int H) {
    acc = v.accent;
    acc2 = v.accent2;
    static const proto::Windows empty;
    static const std::vector<Machine> no_machines;
    const proto::Windows& ws = v.windows ? *v.windows : empty;
    const auto& machines = v.machines ? *v.machines : no_machines;
    const std::vector<Item> items = panel_items(ws, machines, v.pick_buffers ? v.current_window : 0);
    Canvas cv(W, H, Style{c::text, c::crust});
    cv.hit_rect(0, 0, W, H, Target{Hit::list, -1});
    const int wi = v.zoom_window;
    if (wi < 0 || wi >= static_cast<int>(ws.list.size())) return cv;
    const auto& w = ws.list[static_cast<std::size_t>(wi)];
    std::vector<int> item_of(w.tabs.size(), -1);
    for (int i = 0; i < static_cast<int>(items.size()); ++i)
        if (items[static_cast<std::size_t>(i)].window == wi && items[static_cast<std::size_t>(i)].is_tab() &&
            items[static_cast<std::size_t>(i)].machine < 0)
            item_of[static_cast<std::size_t>(items[static_cast<std::size_t>(i)].tab)] = i;

    // the cards
    const GridArea a = zoom_grid_area(W, H);
    const int focus = v.hover.hit == Hit::card ? v.hover.index : v.selected;
    tab_grid(cv, w, item_of, a.x, a.y, a.w, a.h, v.hover, v.now_ms, w.id == v.current_window, v.current_tab, v.here, focus);

    // the header pill: the window, how many tabs, what's going on; which window of how many
    {
        int busy = 0, live = 0, pos = 0, nwin = 0;
        for (const auto& t : w.tabs) {
            busy += t.running || !is_shell(t.program);
            live += v.now_ms - t.active_ms < 2000;
        }
        for (std::size_t k = 0; k < ws.list.size(); ++k) {
            if (static_cast<int>(k) == wi) pos = nwin;
            ++nwin;
        }
        std::string info = " " + std::to_string(w.tabs.size()) + (w.tabs.size() == 1 ? " tab" : " tabs");
        if (busy) info += " · " + std::to_string(busy) + " busy";
        if (live) info += " · ● " + std::to_string(live) + " live";
        info += w.id == v.current_window ? " · this window " : w.clients ? " · open elsewhere " : " ";
        const std::string name = " ⚡ " + fit(w.name, 24) + " ";
        const std::string where = nwin > 1 ? " ‹ " + std::to_string(pos + 1) + "/" + std::to_string(nwin) + " › " : "";
        const int pw = text_width(name) + text_width(info) + text_width(where);
        int x = std::max(0, (W - pw) / 2);
        const int x0 = x;
        x = cv.text(x, 1, name, Style{c::crust, acc, true});
        cv.tint_bg(x0, 1, text_width(name), acc, acc2);
        x = cv.text(x, 1, info, Style{c::subtext1, c::surface0});
        if (!where.empty()) cv.text(x, 1, where, Style{c::overlay1, c::mantle, true});
        cv.shade(x0 + 1, 2, std::min(pw, W - x0 - 1), 1, c::crust, 0.4f);
    }
    // the hints, bottom centre
    if (H >= 6) {
        const std::string hint = W >= 78 ? " ←→↑↓ move   ⌃Z closer   ↵ open   ⇥ next window   esc back "
                                         : " ←→↑↓  ⌃Z closer  ↵ open  esc ";
        const int hw = text_width(hint);
        const int x = std::max(0, (W - hw) / 2);
        cv.text(x, H - 2, hint, Style{c::overlay1, c::surface0}, {}, W);
        cv.shade(x + 1, H - 1, std::min(hw, W - x - 1), 1, c::crust, 0.45f);
    }
    return cv;
}

Canvas zoomed(const PanelView& v, int W, int H) {
    if (v.zoom_window >= 0) return window_zoomed(v, W, H);
    return staged(v, W, H);
}

}  // namespace

// ── a window's tabs, all at once ─────────────────────────────────────────────────
//
//   ╭ 1 zero ──────── ✓ ╮  ╭ 2 api ──── ◌ cargo ╮  ╭ 3 logs ─────── ╮
//   │ $ make           │  │    Compiling api …   │  │ GET /health 200    │
//   │ $ █              │  │    Building [===> ]  │  │ GET /users  200    │
//   ╰ ~/…/zero     now ╯  ╰ ~/…/api   ● live ╯  ╰ /var/log      2m ╯
//
// Selecting a window in the menu shows every tab of it like this (an
// exposé): each card the tab's real screen, live, cropped to where things
// happen (around its cursor); the tab the window shows ringed in the
// accent, the one under the mouse lifted and brightened. A click on a card
// opens that tab.

GridShape grid_shape(int total, int W, int H) {
    GridShape g;
    if (total <= 0) return g;
    constexpr int kMinW = 22, kMinH = 5;  // smaller and a card can't be read: show fewer, and say how many more
    // how many cards fit at a readable size
    int room = 0;
    for (int k = 1; k <= total; ++k) {
        const int cwk = (W - (k - 1) * 2) / k;
        if (cwk < kMinW) break;
        const int rmax = (H + 1) / (kMinH + 1);
        room = std::max(room, std::min(total, k * std::max(rmax, 0)));
    }
    room = std::max(room, 1);
    g.overflow = room < total;
    g.slots = g.overflow ? std::max(1, room - 1) : total;  // (the last slot: "+N more")
    const int n = g.slots + (g.overflow ? 1 : 0);
    // the layout whose cards show the most of a screen: each card a scaled-down
    // window (the tabs are about this area's shape), not a wide sliver
    double best = -1;
    long best_area = -1;
    for (int k = 1; k <= n; ++k) {
        const int rws = (n + k - 1) / k;
        const int cw = (W - (k - 1) * 2) / k, ch = std::min((H - (rws - 1)) / rws, cw / 2 + 3);
        if (cw < kMinW || ch < kMinH) continue;
        const double fit = std::min(static_cast<double>(cw) / W, static_cast<double>(ch) / std::max(H, 1));
        const long area = static_cast<long>(cw) * ch;
        if (fit > best + 1e-9 || (fit > best - 1e-9 && area > best_area)) best = fit, best_area = area, g.cols = k;
    }
    if (best < 0) g.cols = std::max(1, std::min(n, W / (kMinW + 2)));
    return g;
}

GridArea zoom_grid_area(int W, int H) { return {3, 3, std::max(1, W - 6), std::max(1, H - 7)}; }

namespace {

/// Every tab of window `w` as a card in a grid filling (x0, y0, W, H).
/// `items` maps each card to its menu item (a click there opens it);
/// `focus_item`, if any, is the card the keyboard is on (lifted, kept in view).
void tab_grid(Canvas& cv, const proto::WindowInfo& w, const std::vector<int>& item_of, int x0, int y0, int W, int H,
              const Target& hover, std::int64_t now_ms, bool own, std::uint32_t own_tab, const proto::ScreenShot* here,
              int focus_item) {
    const int total = static_cast<int>(w.tabs.size());
    if (total == 0 || W < 12 || H < 4) return;
    const GridShape g = grid_shape(total, W, H);
    // which tabs get a card: all of them, or (too many) a run of them around the focused / shown / hovered one
    std::vector<int> picks;
    const bool overflow = g.overflow;
    const int slots = g.slots;
    {
        int focus = 0;
        for (int i = 0; i < total; ++i)
            if (w.tabs[static_cast<std::size_t>(i)].id == w.active) focus = i;
        for (int i = 0; i < total; ++i)
            if (item_of[static_cast<std::size_t>(i)] == focus_item) focus = i;
        for (int i = 0; focus_item < 0 && i < total; ++i)
            if (hover.hit == Hit::card && item_of[static_cast<std::size_t>(i)] == hover.index) focus = i;
        const int start = std::clamp(focus - slots / 2, 0, std::max(0, total - slots));
        for (int i = start; i < start + slots && i < total; ++i) picks.push_back(i);
    }
    const int n = static_cast<int>(picks.size()) + (overflow ? 1 : 0);
    const int cols = std::min(g.cols, std::max(1, n));
    const int rws = (n + cols - 1) / cols;
    const int cw = (W - (cols - 1) * 2) / cols, ch = std::min((H - (rws - 1)) / rws, cw / 2 + 3);
    const int gw = cols * cw + (cols - 1) * 2, gh = rws * ch + (rws - 1);
    const int gx = x0 + (W - gw) / 2, gy = y0 + std::max(0, (H - gh) / 2);
    for (int slot = 0; slot < n; ++slot) {
        const int row = slot / cols, col = slot % cols;
        const int in_row = row == rws - 1 ? n - row * cols : cols;  // the last row, centred
        const int rx = gx + (cols - in_row) * (cw + 2) / 2;
        const int x = rx + col * (cw + 2), y = gy + row * (ch + 1);
        if (slot == static_cast<int>(picks.size())) {  // "+N more": the rest, by name
            const Style b{c::surface2, c::base};
            for (int r = y; r < y + ch; ++r) cv.fill(x, r, cw, Style{c::subtext0, c::base});
            for (int k = x + 1; k < x + cw - 1; ++k) cv.text(k, y, "╌", b), cv.text(k, y + ch - 1, "╌", b);
            for (int r = y + 1; r < y + ch - 1; ++r) cv.text(x, r, "╎", b), cv.text(x + cw - 1, r, "╎", b);
            const int more = total - static_cast<int>(picks.size());
            cv.text(x + 2, y + 1, "+" + std::to_string(more) + " more", Style{c::text, c::base, true});
            int yy = y + 2;
            for (int i = 0; i < total && yy < y + ch - 1; ++i) {
                if (std::ranges::find(picks, i) != picks.end()) continue;
                cv.text(x + 2, yy++, std::to_string(i + 1) + " " + fit(w.tabs[static_cast<std::size_t>(i)].label, cw - 6),
                        Style{c::overlay1, c::base}, Target{Hit::card, item_of[static_cast<std::size_t>(i)]}, x + cw - 1);
            }
            continue;
        }
        const int i = picks[static_cast<std::size_t>(slot)];
        const auto& t = w.tabs[static_cast<std::size_t>(i)];
        const Target tt{Hit::card, item_of[static_cast<std::size_t>(i)]};
        const bool lifted = hover == tt || (focus_item >= 0 && tt.index == focus_item), shown = t.id == w.active;
        const std::uint32_t edge = lifted ? acc : shown ? blend(acc, c::surface2, 0.35f) : c::surface1;
        // the card: a shadow, its frame, the screen inside
        cv.shade(x + 1, y + ch, cw, 1, c::crust, lifted ? 0.6f : 0.35f);
        cv.shade(x + cw, y + 1, 1, ch, c::crust, lifted ? 0.6f : 0.35f);
        for (int r = y; r < y + ch; ++r) cv.fill(x, r, cw, Style{c::text, c::mantle}, tt);
        const proto::ScreenShot& shot = t.screen.rows.empty() && own && t.id == own_tab && here ? *here : t.screen;
        if (!shot.rows.empty() && cw > 2 && ch > 2) {  // its real screen: the last lines that say something, to the cursor
            proto::ScreenShot tail = shot;
            int last = shot.cursor ? static_cast<int>(shot.cursor_row) : -1;
            for (int k = static_cast<int>(shot.rows.size()) - 1; k > last; --k) {
                bool any = false;
                for (const auto& run : shot.rows[static_cast<std::size_t>(k)])
                    if (run.text.find_first_not_of(' ') != std::string::npos || run.bg != proto::kDefaultColor) any = true;
                if (any) last = k;
            }
            const int first = std::max(0, last + 1 - (ch - 2));
            tail.rows.assign(shot.rows.begin() + first, shot.rows.begin() + std::max(first, last + 1));
            tail.cursor_row = static_cast<std::uint16_t>(std::max(0, static_cast<int>(shot.cursor_row) - first));
            tail.cursor = shot.cursor && static_cast<int>(shot.cursor_row) >= first;
            Canvas inner(cw - 2, ch - 2, Style{proto::kDefaultColor, proto::kDefaultColor});
            paint_screen(inner, tail, cw - 2, ch - 2);
            if (!lifted) inner.shade(0, 0, cw - 2, ch - 2, c::crust, shown ? 0.12f : 0.3f);
            cv.blit(inner, x + 1, y + 1);
        } else {
            cv.text(x + (cw - 3) / 2, y + ch / 2, "…", Style{c::overlay0, c::mantle});
        }
        const Style b{edge, c::mantle, lifted || shown};
        for (int k = x + 1; k < x + cw - 1; ++k) cv.text(k, y, "─", b), cv.text(k, y + ch - 1, "─", b);
        for (int r = y + 1; r < y + ch - 1; ++r) cv.text(x, r, "│", b), cv.text(x + cw - 1, r, "│", b);
        cv.text(x, y, "╭", b), cv.text(x + cw - 1, y, "╮", b), cv.text(x, y + ch - 1, "╰", b), cv.text(x + cw - 1, y + ch - 1, "╯", b);
        // title strip on the top edge: number, name, and what it's doing on the right
        const Status st = status_of(t);
        const std::string num = " " + std::to_string(i + 1) + " ";
        int tx = cv.text(x + 2, y, num, Style{lifted || shown ? c::crust : c::subtext0, lifted || shown ? acc : c::surface0, true});
        if (lifted || shown) cv.tint_bg(x + 2, y, text_width(num), acc, acc2);
        const std::string right = st.glyph == "›" ? std::string{} : " " + st.glyph + " " + fit(st.text, std::max(0, cw / 3)) + " ";
        const int rw = text_width(right);
        tx = cv.text(tx, y, " " + fit(t.label, std::max(1, cw - 8 - rw)) + " ", Style{shown ? c::text : c::subtext1, c::mantle, shown});
        if (!right.empty() && x + cw - 2 - rw > tx) cv.text(x + cw - 2 - rw, y, right, Style{st.fg, c::mantle});
        // footer on the bottom edge: its folder, and when it last spoke (or ● live)
        const bool live = now_ms - t.active_ms < 2000;
        const std::string age = live ? " ● live " : " " + ago(t.active_ms, now_ms) + " ";
        const int aw = text_width(age);
        cv.text(x + 2, y + ch - 1, " " + fit_path(pretty_cwd(t.cwd), std::max(1, cw - 7 - aw)) + " ", Style{c::blue, c::mantle});
        cv.text(x + cw - 2 - aw, y + ch - 1, age, Style{live ? c::green : c::overlay0, c::mantle});
        cv.hit_rect(x, y, cw, ch, tt);
    }
}

}  // namespace

Canvas staged(const PanelView& v, int W, int H) {
    acc = v.accent;
    acc2 = v.accent2;
    static const proto::Windows empty;
    static const std::vector<Machine> no_machines;
    static const std::vector<Found> no_found;
    const proto::Windows& ws = v.windows ? *v.windows : empty;
    const auto& machines = v.machines ? *v.machines : no_machines;
    g_machines = &machines;
    const auto& found = v.found ? *v.found : no_found;
    const std::vector<Item> items = panel_items(ws, machines, v.pick_buffers ? v.current_window : 0);
    const int n = static_cast<int>(items.size()), nfound = static_cast<int>(found.size());
    const bool zoom = v.zoom && v.mode == PanelMode::list;
    const bool search = v.mode == PanelMode::search;
    const bool aside = v.mode == PanelMode::keys || v.mode == PanelMode::settings || v.mode == PanelMode::themes;  // pages with nothing to preview

    // what's shown: the row under the mouse, else the selection
    int show = v.hover.hit == Hit::row || v.hover.hit == Hit::row_rename || v.hover.hit == Hit::row_close ? v.hover.index : v.selected;
    const Found* picked = nullptr;
    if (search) {
        const int f = v.hover.hit == Hit::found ? v.hover.index : v.selected;
        picked = f >= 0 && f < nfound ? &found[static_cast<std::size_t>(f)] : nullptr;
        show = picked ? picked->item : -2;
    }
    const bool shell_pick = search && picked && picked->kind == Found::Kind::buffer;
    const proto::ScreenShot* shell_shot = shell_pick ? shell_screen(ws, static_cast<std::uint32_t>(picked->target.index)) : nullptr;
    const auto tab_of = [&](int i) -> std::pair<const proto::WindowInfo*, const proto::TabInfo*> {
        if (i < 0 || i >= n) return {nullptr, nullptr};
        const Item it = items[static_cast<std::size_t>(i)];
        if (it.machine >= 0 || it.window < 0) return {nullptr, nullptr};
        const auto& w = ws.list[static_cast<std::size_t>(it.window)];
        if (it.tab >= 0) return {&w, &w.tabs[static_cast<std::size_t>(it.tab)]};
        for (const auto& t : w.tabs)
            if (t.id == w.active) return {&w, &t};
        return {&w, w.tabs.empty() ? nullptr : &w.tabs.front()};
    };
    auto [win, tab] = aside ? std::pair<const proto::WindowInfo*, const proto::TabInfo*>{} : tab_of(show);
    const bool real = tab != nullptr;
    if (!real)  // nothing with a screen selected: the tab you're on, dimmed, behind
        for (int i = 0; i < n && !tab; ++i) {
            const auto [w2, t2] = tab_of(i);
            if (w2 && t2 && w2->id == v.current_window && t2->id == v.current_tab) win = w2, tab = t2;
        }

    Canvas cv(W, H, Style{proto::kDefaultColor, proto::kDefaultColor});
    // a window (not one of its tabs): every tab of it, as cards, over its shown tab dimmed far back
    const bool win_row = real && !zoom && show >= 0 && show < n && items[static_cast<std::size_t>(show)].is_window() &&
                         items[static_cast<std::size_t>(show)].machine < 0 && win && !win->tabs.empty();
    // the list's height goes by the selection (the client scrolls it the same way), not the hover
    const bool compact_list = v.mode == PanelMode::list && !zoom && v.selected >= 0 && v.selected < n &&
                              items[static_cast<std::size_t>(v.selected)].is_window();
    if (tab) {
        // this terminal's own tab, before the server's preview of it arrives: the screen it's showing
        const bool own = win && win->id == v.current_window && tab->id == v.current_tab;
        if (shell_shot) paint_screen(cv, *shell_shot, W, H);
        else paint_screen(cv, tab->screen.rows.empty() && own && v.here ? *v.here : tab->screen, W, H);
    }
    cv.hit_rect(0, 0, W, H, Target{Hit::preview, real ? show : -1});
    if (!real && !shell_shot) cv.shade(0, 0, W, H, c::crust, 0.6f);
    if (win_row) {
        cv.shade(0, 0, W, H, c::crust, 0.82f);
        CardRect r = stage_card(W, H, search ? nfound : n, compact_list);
        std::vector<int> item_of(win->tabs.size(), show);
        for (int i = 0; i < n; ++i)
            if (items[static_cast<std::size_t>(i)].window == items[static_cast<std::size_t>(show)].window && items[static_cast<std::size_t>(i)].is_tab() &&
                items[static_cast<std::size_t>(i)].machine < 0)
                item_of[static_cast<std::size_t>(items[static_cast<std::size_t>(i)].tab)] = i;
        const int top = 2, bottom = std::max(top + 4, r.y - 1);
        tab_grid(cv, *win, item_of, 2, top, W - 4, bottom - top, v.hover, v.now_ms, win->id == v.current_window, v.current_tab, v.here);
        // the header: the window, its tabs, what's going on in them
        int busy = 0, live = 0;
        for (const auto& t : win->tabs) {
            busy += t.running || !is_shell(t.program);
            live += v.now_ms - t.active_ms < 2000;
        }
        const std::string name = " ⚡ " + fit(win->name, 24) + " ";
        std::string info = " " + std::to_string(win->tabs.size()) + (win->tabs.size() == 1 ? " tab" : " tabs");
        if (busy) info += " · " + std::to_string(busy) + " busy";
        if (live) info += " · ● " + std::to_string(live) + " live";
        info += win->id == v.current_window ? " · this window " : win->clients ? " · open elsewhere " : " ";
        const std::string hint = " click a tab to open it ";
        const int pw = text_width(name) + text_width(info) + (W >= 70 ? text_width(hint) : 0);
        int x = std::max(0, (W - pw) / 2);
        const int x0 = x;
        x = cv.text(x, 0, name, Style{c::crust, acc, true});
        cv.tint_bg(x0, 0, x - x0, acc, acc2);
        x = cv.text(x, 0, info, Style{c::subtext1, c::surface0});
        if (W >= 70) cv.text(x, 0, hint, Style{c::overlay0, c::mantle});
        cv.shade(x0 + 1, 1, std::min(pw, W - x0 - 1), 1, c::crust, 0.35f);
    }

    // A shell preview gets the same centered pill as a tab zoom, using its own identity.
    if (shell_pick && win && tab) {
        proto::TabInfo shell_tab;
        shell_tab.id = static_cast<std::uint32_t>(picked->target.index);
        shell_tab.label = picked->title;
        shell_tab.title = picked->shell.title;
        shell_tab.program = picked->shell.process == "shell prompt" ? "" : picked->shell.process;
        shell_tab.running = picked->glyph == "●";
        shell_tab.cwd = picked->shell.folder;
        shell_tab.active_ms = v.now_ms;
        shell_tab.size = tab->size;
        if (shell_shot && shell_shot->cols) shell_tab.size.cols = shell_shot->cols;
        const std::string_view hint = v.zoom ? "⌃Z back" : std::string_view{};
        tab_pill(cv, 0, 0, W, *win, shell_tab, v.now_ms, 0, 0, hint,
                 v.zoom ? PillAlign::center : PillAlign::right);
    } else if (real && !win_row) {
        int position = 0, total = 0;
        if (zoom)
            for (int i = 0; i < n; ++i)
                if (items[static_cast<std::size_t>(i)].is_tab()) {
                    ++total;
                    if (i <= show) position = total;
                }
        const std::string_view hint = zoom ? (v.zoom_parent ? "←→ flip  ↵ open  ⌃Z all tabs" : "←→ flip  ↵ open  ⌃Z back")
                                          : std::string_view{};
        tab_pill(cv, 0, 0, W, *win, *tab, v.now_ms, position, total, hint,
                 v.zoom ? PillAlign::center : PillAlign::right);
    }

    // a window on another machine, with its tabs' last lines: those, as cards
    const RemoteWin* remote = nullptr;
    std::string remote_host;
    if (!real && !aside && !zoom && show >= 0 && show < n) {
        const Item& it = items[static_cast<std::size_t>(show)];
        if (it.machine >= 0 && it.remote >= 0 && it.machine < static_cast<int>(machines.size())) {
            const Machine& mc = machines[static_cast<std::size_t>(it.machine)];
            if (it.remote < static_cast<int>(mc.windows.size()) && !mc.windows[static_cast<std::size_t>(it.remote)].cards.empty()) {
                remote = &mc.windows[static_cast<std::size_t>(it.remote)];
                remote_host = mc.host;
            }
        }
    }
    if (remote) {
        proto::WindowInfo w;
        w.name = remote->name;
        w.tabs = remote->cards;
        w.active = 0;
        const CardRect r = stage_card(W, H, search ? nfound : n, compact_list);
        std::vector<int> item_of(w.tabs.size(), show);  // (a click on any of them opens the window there)
        tab_grid(cv, w, item_of, 2, 2, W - 4, std::max(6, r.y - 3), v.hover, 0, false, 0, nullptr);
        const std::string name = " ⇄ " + fit(remote->name, 20) + " ", where = " @ " + fit(remote_host, 24) + " · " + remote->detail + " ";
        const int pw = text_width(name) + text_width(where);
        int x = std::max(0, (W - pw) / 2);
        const int x0 = x;
        x = cv.text(x, 0, name, Style{c::crust, c::teal, true});
        cv.text(x, 0, where, Style{c::subtext1, c::surface0});
        cv.shade(x0 + 1, 1, std::min(pw, W - x0 - 1), 1, c::crust, 0.35f);
    }

    // what has no screen: a box that says what ↵ will do
    if (!real && !aside && !remote && !shell_pick) {
        const int bw = std::min(W - 8, 72), bh = std::min(12, std::max(6, H / 2 - 2));
        const int bx = (W - bw) / 2, by = std::max(1, (H - stage_card(W, H, search ? nfound : n).h) / 2 - bh / 2);
        box(cv, bx, by, bw, bh);
        PanelLayout pl;
        pl.pv_x = bx + 3;
        pl.pv_y = by + 1;
        pl.pv_w = bw - 6;
        pl.pv_h = bh - 2;
        if (search && picked) {
            cv.text(pl.pv_x, pl.pv_y, picked->title, Style{c::lavender, c::base, true}, {}, pl.pv_x + pl.pv_w);
            std::string about = picked->about.empty() ? picked->detail : picked->about;
            int y = pl.pv_y + 2;
            while (!about.empty() && y < pl.pv_y + pl.pv_h - 1) {
                std::string line = fit(about, pl.pv_w);
                if (text_width(about) > pl.pv_w) {
                    line = line.substr(0, line.size() - 3);
                    if (const auto sp = line.rfind(' '); sp != line.npos && sp > 8) line.resize(sp);
                }
                cv.text(pl.pv_x, y++, line, Style{c::subtext0, c::base}, {}, pl.pv_x + pl.pv_w);
                about.erase(0, line.size());
                while (!about.empty() && about.front() == ' ') about.erase(0, 1);
            }
            cv.text(pl.pv_x, std::min(y + 1, pl.pv_y + pl.pv_h - 1), "↵  to do it", Style{c::overlay0, c::base}, {}, pl.pv_x + pl.pv_w);
        } else if (search && !v.input.empty()) {
            cv.text(pl.pv_x, pl.pv_y, "＋ a new window named “" + std::string(v.input) + "”", Style{c::green, c::base, true}, {},
                    pl.pv_x + pl.pv_w);
            cv.text(pl.pv_x, pl.pv_y + 2, "↵  to open it", Style{c::overlay0, c::base}, {}, pl.pv_x + pl.pv_w);
        } else {
            paint_preview(cv, pl, ws, items, show, v.now_ms, false);
        }
        cv.shade(bx + 2, by + bh, bw, 1, c::crust, 0.5f);
        cv.shade(bx + bw, by + 1, 2, bh, c::crust, 0.5f);
    }

    // the same floating tab-menu card, in normal and zoomed stage views
    {
        CardRect r = stage_card(W, H, search ? nfound : n, compact_list, true);
        if (aside) {  // keys, settings and themes: a taller card, centred
            const int rows = v.mode == PanelMode::keys ? 29 : v.mode == PanelMode::themes ? 24 : (v.settings ? static_cast<int>(v.settings->size()) : 10) + 7;
            r.h = std::min(H - 1, rows);
            r.x = (W - r.w) / 2;
            r.y = std::max(0, (H - r.h) / 2 - 1);
        }
        PanelView cardv = v;
        cardv.card = true;
        const int card_rows = std::max(1, r.h - 3);
        const int total_rows = search ? nfound : n + 1;
        cardv.selected = std::clamp(cardv.selected, 0, std::max(0, total_rows - 1));
        cardv.scroll = std::clamp(cardv.scroll, 0, std::max(0, total_rows - card_rows));
        if (cardv.selected < cardv.scroll) cardv.scroll = cardv.selected;
        if (cardv.selected >= cardv.scroll + card_rows) cardv.scroll = cardv.selected - card_rows + 1;
        const Canvas card = panel(cardv, r.w, r.h);
        cv.shade(r.x + 2, r.y + r.h, r.w, 1, c::crust, 0.55f);  // the shadow: below, and to the right
        cv.shade(r.x + r.w, r.y + 1, 2, r.h, c::crust, 0.55f);
        cv.blit(card, r.x, r.y);
    }
    return cv;
}

Canvas history(const proto::HistoryView& hv, int width, int height, std::uint32_t accent, std::string_view query, bool typing,
               const std::function<void(Canvas&)>& mark, bool news) {
    constexpr std::uint32_t D = proto::kDefaultColor;
    Canvas cv(width, height, Style{D, D});
    for (int r = 0; r < std::min(height, static_cast<int>(hv.shot.rows.size())); ++r) {
        int col = 0;
        for (const auto& run : hv.shot.rows[static_cast<std::size_t>(r)]) {
            std::uint32_t fg = run.fg, bg = run.bg;
            if (run.attr & proto::run_reverse) {
                std::swap(fg, bg);
                if (fg == D) fg = c::base;  // (reverse of the defaults: something visible)
                if (bg == D) bg = c::text;
            }
            const Style st{fg, bg, (run.attr & proto::run_bold) != 0, (run.attr & proto::run_dim) != 0,
                           (run.attr & proto::run_italic) != 0, (run.attr & proto::run_underline) != 0};
            for (std::size_t i = 0; i < run.text.size();) {
                char32_t cp;
                const std::size_t len = next_cp(run.text, i, cp);
                const int cw = std::max(1, text_width(run.text.substr(i, len)));
                i += len;
                if (col + cw <= width) cv.put(col, r, cp, cw, st);
                col += cw;
            }
        }
    }
    // the search's matches: all of them lit, the one you're on brighter
    for (const auto& mk : hv.marks)
        for (int x = mk.col; x < std::min<int>(mk.col + mk.len, width); ++x)
            if (mk.row < height) cv.recolor(x, mk.row, c::crust, mk.current ? c::peach : c::yellow);
    if (mark) mark(cv);  // the selection, the link under the pointer

    // an overlay scrollbar, as a native one: just the thumb, on the last column
    if (hv.total > 0 && height >= 3 && width >= 10) {
        const int all = hv.total + height;
        const int size = std::clamp(height * height / all, 1, height);
        const int top = (hv.total - std::min(hv.offset, hv.total)) * (height - size) / std::max(1, hv.total);
        for (int y = top; y < top + size && y < height; ++y) cv.text(width - 1, y, "▐", Style{c::overlay1, c::surface0});
    }

    // the pill, top right: where you are, the search, how to get back
    std::string where = hv.offset ? " ↑ " + std::to_string(hv.offset) + (hv.offset == 1 ? " line up " : " lines up ") : " the screen ";
    std::string how = width >= 70 ? " type or click to return · / search " : " esc ";
    std::string q;
    if (typing || !query.empty()) {
        q = " / " + std::string(query) + (typing ? "▏" : "") + " ";
        how = hv.missed ? " no more · n/N  esc " : typing ? " ↵ keep  esc " : " n older  N newer  esc ";
    }
    const std::string fresh = news ? " ● new output ↓ " : "";
    const int x = std::max(0, width - 1 - text_width(where) - text_width(q) - text_width(how) - text_width(fresh) - 1);
    int e = cv.text(x, 0, where, Style{c::crust, accent, true});
    if (!q.empty()) e = cv.text(e, 0, q, Style{hv.missed ? c::red : c::text, c::surface0, true});
    if (!fresh.empty()) e = cv.text(e, 0, fresh, Style{c::green, c::surface0, true});
    cv.text(e, 0, how, Style{c::subtext0, c::surface0});
    return cv;
}

Canvas history_frame(const proto::HistoryView& hv, const proto::ScreenShot& background, int width, int height, int x, int y,
                     int frame_width, int frame_height, std::uint32_t accent, std::string_view query, bool typing,
                     const std::function<void(Canvas&)>& mark, bool news) {
    acc = accent;
    acc2 = accent;
    constexpr std::uint32_t D = proto::kDefaultColor;
    Canvas cv(width, height, Style{D, D});
    paint_screen(cv, background, width, height);
    Canvas frame = history(hv, frame_width, frame_height, accent, query, typing, mark, news);
    cv.blit(frame, x, y);
    return cv;
}

}  // namespace zero::ui
