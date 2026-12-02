// zero's overlays, drawn with maya. Catppuccin Mocha throughout.

#include <algorithm>
#include <cstdlib>

#include <maya/maya.hpp>

#include "zero/client/keys.hpp"
#include "zero/ui/fuzzy.hpp"
#include "zero/ui/overlay.hpp"

namespace zero::ui {

using namespace maya;
using namespace maya::dsl;

namespace {

// ── palette (Catppuccin Mocha) ────────────────────────────────────────────
namespace c {
constexpr auto crust    = Color::hex(0x11111b);
constexpr auto mantle   = Color::hex(0x181825);
constexpr auto base     = Color::hex(0x1e1e2e);
constexpr auto surface0 = Color::hex(0x313244);
constexpr auto surface1 = Color::hex(0x45475a);
constexpr auto overlay0 = Color::hex(0x6c7086);
constexpr auto overlay1 = Color::hex(0x7f849c);
constexpr auto subtext0 = Color::hex(0xa6adc8);
constexpr auto text     = Color::hex(0xcdd6f4);
constexpr auto mauve    = Color::hex(0xcba6f7);
constexpr auto pink     = Color::hex(0xf5c2e7);
constexpr auto blue     = Color::hex(0x89b4fa);
constexpr auto sapphire = Color::hex(0x74c7ec);
constexpr auto teal     = Color::hex(0x94e2d5);
constexpr auto green    = Color::hex(0xa6e3a1);
constexpr auto yellow   = Color::hex(0xf9e2af);
constexpr auto peach    = Color::hex(0xfab387);
constexpr auto red      = Color::hex(0xf38ba8);
}  // namespace c

Style ink(Color col) { return Style{}.with_fg(col); }
Style inkb(Color col, Color bg) { return Style{}.with_fg(col).with_bg(bg); }

template <class N>
Element el(N&& n) {
    if constexpr (std::is_same_v<std::remove_cvref_t<N>, Element>) return std::forward<N>(n);
    else return n.build();
}

// ── text helpers (manual column layout: exact and cheap) ──────────────────

std::size_t cp_len(std::string_view s) {
    std::size_t n = 0;
    for (unsigned char ch : s) n += (ch & 0xc0) != 0x80;
    return n;
}

/// Cut to `w` codepoints with an ellipsis, or pad with spaces to exactly `w`.
std::string fit(std::string_view s, std::size_t w) {
    std::string out;
    std::size_t n = 0, i = 0;
    const std::size_t len = cp_len(s);
    const std::size_t keep = len > w ? (w > 0 ? w - 1 : 0) : len;
    while (i < s.size() && n < keep) {
        std::size_t j = i + 1;
        while (j < s.size() && (static_cast<unsigned char>(s[j]) & 0xc0) == 0x80) ++j;
        out.append(s.substr(i, j - i));
        i = j;
        ++n;
    }
    if (len > w && w > 0) {
        out += "…";
        ++n;
    }
    out.append(w > n ? w - n : 0, ' ');
    return out;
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
    if (s < 5) return "now";
    if (s < 60) return std::to_string(s) + "s";
    if (s < 3600) return std::to_string(s / 60) + "m";
    if (s < 86400) return std::to_string(s / 3600) + "h";
    return std::to_string(s / 86400) + "d";
}

/// What a tab is doing, in one word: the foreground program, else the title.
std::string activity(const proto::TabInfo& s) {
    std::string p = s.program;
    static constexpr std::string_view shells[] = {"bash", "zsh", "fish", "sh", "dash", "nu", "elvish", "xonsh"};
    const bool shell = p.empty() || std::ranges::find(shells, std::string_view(p)) != std::end(shells);
    if (!shell) return p;
    return s.running ? "running" : (p.empty() ? "shell" : p);
}

/// `name` with fuzzy hits highlighted, padded to `w`.
Element highlighted(std::string_view name, const std::vector<std::uint16_t>& hits, std::size_t w, Color base_fg,
                    Color bg, bool bold) {
    std::vector<Element> parts;
    std::string run;
    bool run_hit = false;
    auto flush = [&] {
        if (run.empty()) return;
        Style st = inkb(run_hit ? c::pink : base_fg, bg);
        if (run_hit || bold) st = st.with_bold();
        if (run_hit) st = st.with_underline();
        parts.push_back(el(text(run, st)));
        run.clear();
    };
    const std::string shown = fit(name, w);
    for (std::size_t i = 0; i < shown.size(); ++i) {
        const bool hit = i < name.size() && std::ranges::find(hits, static_cast<std::uint16_t>(i)) != hits.end();
        if (hit != run_hit) {
            flush();
            run_hit = hit;
        }
        run.push_back(shown[i]);
    }
    flush();
    return el(h(std::move(parts)));
}

/// maya renders the card; we place it on the screen centred, row by row.
std::string place(const Element& card, int width, proto::Size screen, bool clear_bg) {
    const std::string body = render_to_string_ansi(card, width);
    std::vector<std::string_view> lines;
    for (std::size_t i = 0; i <= body.size();) {
        const auto nl = body.find('\n', i);
        const auto end = nl == std::string::npos ? body.size() : nl;
        lines.emplace_back(std::string_view(body).substr(i, end - i));
        if (nl == std::string::npos) break;
        i = nl + 1;
    }
    const int top = std::max(0, (screen.rows - static_cast<int>(lines.size())) / 2);
    const int left = std::max(0, (screen.cols - width) / 2);
    std::string out = "\x1b[?2026h\x1b[?25l";
    if (clear_bg) out += "\x1b[0m\x1b[48;2;17;17;27m\x1b[2J";  // crust backdrop
    for (std::size_t i = 0; i < lines.size() && top + static_cast<int>(i) < screen.rows; ++i) {
        out += "\x1b[" + std::to_string(top + i + 1) + ";" + std::to_string(left + 1) + "H";
        out.append(lines[i]);
    }
    out += "\x1b[0m\x1b[?2026l";
    return out;
}

Element key_hint(std::string_view key, std::string_view what) {
    return el(h(text(" " + std::string(key) + " ", Style{}.with_fg(c::crust).with_bg(c::overlay1).with_bold()),
                text(" " + std::string(what) + "  ", inkb(c::subtext0, c::base))));
}

Element title_bar(std::string_view right) {
    return el(h(gradient(" ⚡ zero ", c::mauve, c::sapphire, Style{}.with_bold().with_bg(c::base)),
                spacer(), text(std::string(right) + " ", inkb(c::overlay0, c::base))));
}

}  // namespace

// ── zero ls ───────────────────────────────────────────────────────────────

std::string table(const proto::Windows& s, int width, std::int64_t now_ms) {
    if (s.list.empty()) return render_to_string_ansi(el(text("no windows", ink(c::overlay0).with_italic())), width) + "\n";
    width = std::clamp(width, 40, 160);
    const int name_w = 18, act_w = 12, age_w = 5;
    const int cwd_w = std::max(8, width - name_w - act_w - age_w - 10);
    std::vector<Element> rows;
    for (const auto& w : s.list) {
        // the window
        const std::string state = w.clients ? "open" : "in the background";
        rows.push_back(el(h(text(w.clients ? "▣ " : "▢ ", ink(w.clients ? c::green : c::overlay1)),
                            text(w.name, ink(c::text).with_bold()),
                            text("  " + std::to_string(w.tabs.size()) + (w.tabs.size() == 1 ? " tab" : " tabs") + " · " + state +
                                     " · up " + ago(w.created_ms, now_ms),
                                 ink(c::overlay0)))));
        // its tabs
        for (std::size_t i = 0; i < w.tabs.size(); ++i) {
            const auto& t = w.tabs[i];
            const bool last = i + 1 == w.tabs.size();
            const bool shown = t.id == w.active;
            const Color act_c = t.alt_screen ? c::peach : t.running ? c::yellow : c::overlay1;
            rows.push_back(el(h(text(last ? "  ╰ " : "  │ ", ink(c::surface1)),
                                text(std::to_string(i + 1) + " ", ink(shown ? c::mauve : c::overlay0).with_bold()),
                                text(fit(t.label, name_w), ink(shown ? c::text : c::subtext0).with_bold(shown)),
                                text(" " + fit(t.bell ? "! bell" : activity(t), act_w), ink(t.bell ? c::yellow : act_c)),
                                text(" " + fit(pretty_cwd(t.cwd), static_cast<std::size_t>(cwd_w)), ink(c::blue)),
                                text(" " + fit(ago(t.active_ms, now_ms), age_w), ink(c::overlay0)))));
        }
    }
    return render_to_string_ansi(el(v(std::move(rows))), width) + "\n";
}

}  // namespace zero::ui
