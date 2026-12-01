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

/// What a session is doing, in one word: the foreground program, else the title.
std::string activity(const proto::SessionInfo& s) {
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

// ── rows / ranking ────────────────────────────────────────────────────────

std::vector<Row> rows(const proto::Sessions& s, std::string_view current, std::string_view query) {
    struct Scored {
        Row row;
        int score;
        std::int64_t active;
    };
    std::vector<Scored> v;
    for (int i = 0; i < static_cast<int>(s.list.size()); ++i) {
        const auto& si = s.list[static_cast<std::size_t>(i)];
        if (query.empty()) {
            // Most recently active first; the current session last, since
            // you're already there.
            v.push_back({{i, {}}, si.name == current ? -1 : 0, si.active_ms});
        } else if (auto m = fuzzy(si.name, query)) {
            v.push_back({{i, std::move(m->positions)}, m->score, si.active_ms});
        } else if (auto m2 = fuzzy(si.program + " " + pretty_cwd(si.cwd), query)) {
            v.push_back({{i, {}}, m2->score / 2 - 5, si.active_ms});  // matched elsewhere: weaker
        }
    }
    std::ranges::stable_sort(v, [](const Scored& a, const Scored& b) {
        return a.score != b.score ? a.score > b.score : a.active > b.active;
    });
    std::vector<Row> out;
    for (auto& x : v) out.push_back(std::move(x.row));
    bool exact = false;
    for (const auto& si : s.list) exact = exact || si.name == query;
    if (!query.empty() && !exact) out.push_back({-1, {}});
    return out;
}

// ── the switcher ──────────────────────────────────────────────────────────

std::string switcher(const SwitcherView& sv, proto::Size screen) {
    const int width = std::clamp(screen.cols - 6, 40, 132);
    const bool with_preview = width >= 84;
    const int list_w = with_preview ? width * 52 / 100 : width - 4;
    const int max_rows = std::clamp(screen.rows - 12, 3, 18);
    const auto rs = rows(sv.sessions, sv.current, sv.query);
    const int sel = rs.empty() ? -1 : std::clamp(sv.selected, 0, static_cast<int>(rs.size()) - 1);

    // query line
    const std::string count = std::to_string(sv.sessions.list.size()) + (sv.sessions.list.size() == 1 ? " session" : " sessions");
    Element query = el(h(text(" ❯ ", Style{}.with_fg(c::mauve).with_bg(c::base).with_bold()),
                         text(std::string(sv.query), inkb(c::text, c::base).with_bold()),
                         text("▏", inkb(c::mauve, c::base)),
                         sv.query.empty() ? el(text("type to filter, or name a new session", inkb(c::overlay0, c::base).with_italic()))
                                          : el(text("", inkb(c::text, c::base))),
                         spacer()));

    // the list
    const int name_w = std::clamp(list_w / 4, 8, 22);
    const int act_w = std::clamp(list_w / 6, 6, 14);
    const int age_w = 4;
    const int cwd_w = std::max(4, list_w - name_w - act_w - age_w - 10);
    const int first = sel < 0 ? 0 : std::max(0, sel - max_rows + 1);
    std::vector<Element> list;
    for (int i = first; i < static_cast<int>(rs.size()) && i < first + max_rows; ++i) {
        const Row& r = rs[static_cast<std::size_t>(i)];
        const bool on = i == sel;
        const Color bg = on ? c::surface0 : c::base;
        const Element bar = el(text(on ? "▌" : " ", inkb(c::mauve, bg)));
        if (r.session < 0) {
            list.push_back(el(h(bar, text(" + ", inkb(c::green, bg).with_bold()),
                                text("create ", inkb(c::subtext0, bg)),
                                text("\"" + std::string(sv.query) + "\"", inkb(c::green, bg).with_bold()),
                                text(fit("", static_cast<std::size_t>(std::max(0, list_w - 14 - static_cast<int>(cp_len(sv.query))))), inkb(c::text, bg)))));
            continue;
        }
        const auto& s = sv.sessions.list[static_cast<std::size_t>(r.session)];
        const bool cur = s.name == sv.current;
        const Element dot = s.bell        ? el(text(" ! ", inkb(c::yellow, bg).with_bold()))
                            : s.clients   ? el(text(" ● ", inkb(cur ? c::green : c::teal, bg)))
                                          : el(text(" ○ ", inkb(c::overlay0, bg)));
        const Color act_c = s.alt_screen ? c::peach : s.running ? c::yellow : c::overlay1;
        list.push_back(el(h(bar, dot,
                            highlighted(s.name, r.hits, static_cast<std::size_t>(name_w), cur ? c::green : c::text, bg, on),
                            text(" " + fit(activity(s), static_cast<std::size_t>(act_w)), inkb(act_c, bg)),
                            text(" " + fit(pretty_cwd(s.cwd), static_cast<std::size_t>(cwd_w)), inkb(c::blue, bg)),
                            text(" " + fit(ago(s.active_ms, sv.now_ms), age_w) + " ", inkb(c::overlay0, bg)))));
    }
    if (rs.empty()) list.push_back(el(text("  no sessions", inkb(c::overlay0, c::base).with_italic())));
    while (static_cast<int>(list.size()) < std::min(max_rows, std::max<int>(3, static_cast<int>(rs.size()))))
        list.push_back(el(text(" ", inkb(c::text, c::base))));

    // the preview of the selected session
    Element body = el(v(std::move(list)) | grow(1));
    if (with_preview) {
        std::vector<Element> pv;
        std::string pv_title = " preview ";
        if (sel >= 0 && rs[static_cast<std::size_t>(sel)].session >= 0) {
            const auto& s = sv.sessions.list[static_cast<std::size_t>(rs[static_cast<std::size_t>(sel)].session)];
            pv_title = " " + s.name + (s.title.empty() ? "" : " · " + s.title) + " ";
            const int pw = width - list_w - 6;
            const int ph = static_cast<int>(std::max<std::size_t>(3, std::min<std::size_t>(max_rows, rs.size() + 1))) - 2;
            const auto& lines = s.preview;
            const int from = std::max(0, static_cast<int>(lines.size()) - ph);
            for (int i = from; i < static_cast<int>(lines.size()); ++i)
                pv.push_back(el(text(fit(lines[static_cast<std::size_t>(i)], static_cast<std::size_t>(std::max(1, pw))), inkb(c::subtext0, c::mantle))));
            if (pv.empty()) pv.push_back(el(text(fit("(empty)", static_cast<std::size_t>(std::max(1, pw))), inkb(c::overlay0, c::mantle).with_italic())));
        } else if (sel >= 0) {
            pv.push_back(el(text("a fresh shell, named", inkb(c::subtext0, c::mantle))));
            pv.push_back(el(text("\"" + std::string(sv.query) + "\"", inkb(c::green, c::mantle).with_bold())));
        }
        body = el(h(std::move(body),
                    v(std::move(pv)) | grow(1) | border(Round) | bcolor(c::surface1) |
                        btext(fit(pv_title, std::min<std::size_t>(cp_len(pv_title), static_cast<std::size_t>(width - list_w - 8)))) |
                        bgc(c::mantle)) |
                  gap(1));
    }

    // footer: a kill confirmation, a notice, or the key hints
    Element footer = sv.confirm_kill && sel >= 0 && rs[static_cast<std::size_t>(sel)].session >= 0
        ? el(h(text(" kill ", Style{}.with_fg(c::crust).with_bg(c::red).with_bold()),
               text(" " + sv.sessions.list[static_cast<std::size_t>(rs[static_cast<std::size_t>(sel)].session)].name + "?  ",
                    inkb(c::red, c::base).with_bold()),
               key_hint("y", "yes"), key_hint("any key", "no"), spacer()))
        : !sv.notice.empty()
            ? el(h(text(" " + std::string(sv.notice), inkb(c::yellow, c::base)), spacer()))
            : el(h(key_hint("↵", "go"), key_hint("↑↓", "move"), key_hint("^x", "kill"), key_hint("^r", "rename"),
                   key_hint("esc", "close"), spacer()));

    Element card = el(v(title_bar(count), query, text(std::string(static_cast<std::size_t>(width - 4), ' '), inkb(c::text, c::base)),
                        std::move(body), text(" ", inkb(c::text, c::base)), std::move(footer)) |
                      padding(0, 1) | border(Round) | bcolor(c::mauve) | bgc(c::base));
    return place(card, width, screen, true);
}

// ── help ──────────────────────────────────────────────────────────────────

std::string help(proto::Size screen, char prefix) {
    const int width = std::clamp(screen.cols - 8, 40, 72);
    const std::string pk = std::string("^") + prefix;
    std::vector<Element> lines;
    for (const auto& b : keys::bindings()) {
        std::string ks;
        for (char k : b.keys) {
            if (k == ' ') { ks += " "; continue; }
            if (!ks.empty() && ks.back() != ' ') ks += "/";
            ks += k;
        }
        lines.push_back(el(h(text(fit(pk + " " + ks, 12), inkb(c::mauve, c::base).with_bold()),
                             text(std::string(b.help), inkb(c::text, c::base)), spacer())));
    }
    lines.push_back(el(h(text(fit(pk + " " + pk, 12), inkb(c::mauve, c::base).with_bold()),
                         text("send " + pk + " to the program", inkb(c::text, c::base)), spacer())));
    Element card = el(v(title_bar("keys"), text(" ", inkb(c::text, c::base)), v(std::move(lines)),
                        text(" ", inkb(c::text, c::base)),
                        h(text("scroll with your terminal · zero never touches your scrollback", inkb(c::overlay0, c::base).with_italic()), spacer()),
                        text(" ", inkb(c::text, c::base)), h(key_hint("any key", "close"), spacer())) |
                      padding(0, 2) | border(Round) | bcolor(c::mauve) | bgc(c::base));
    return place(card, width, screen, true);
}

std::string prompt(std::string_view title, std::string_view label, std::string_view value, proto::Size screen,
                   bool danger) {
    const int width = std::clamp(screen.cols - 8, 36, 64);
    const Color accent = danger ? c::red : c::mauve;
    Element card = el(v(title_bar(title), text(" ", inkb(c::text, c::base)),
                        h(text(std::string(label) + " ", inkb(c::subtext0, c::base)),
                          text(std::string(value), Style{}.with_fg(c::text).with_bg(c::surface0).with_bold()),
                          text("▏", Style{}.with_fg(accent).with_bg(c::surface0)), spacer() | bgc(c::surface0)),
                        text(" ", inkb(c::text, c::base)), h(key_hint("↵", "ok"), key_hint("esc", "cancel"), spacer())) |
                      padding(0, 2) | border(Round) | bcolor(accent) | bgc(c::base));
    return place(card, width, screen, true);
}

// ── zero ls ───────────────────────────────────────────────────────────────

std::string table(const proto::Sessions& s, int width, std::int64_t now_ms) {
    if (s.list.empty()) return render_to_string_ansi(el(text("no sessions", ink(c::overlay0).with_italic())), width) + "\n";
    width = std::clamp(width, 40, 160);
    const int name_w = 18, act_w = 12, age_w = 5, cl_w = 4;
    const int cwd_w = std::max(8, width - name_w - act_w - age_w - cl_w - 8);
    std::vector<Element> rows;
    rows.push_back(el(h(text("  " + fit("SESSION", name_w), ink(c::overlay0).with_bold()),
                        text(" " + fit("DOING", act_w), ink(c::overlay0).with_bold()),
                        text(" " + fit("WHERE", static_cast<std::size_t>(cwd_w)), ink(c::overlay0).with_bold()),
                        text(" " + fit("UP", age_w), ink(c::overlay0).with_bold()),
                        text(" " + fit("ATT", cl_w), ink(c::overlay0).with_bold()))));
    for (const auto& si : s.list) {
        const Color act_c = si.alt_screen ? c::peach : si.running ? c::yellow : c::overlay1;
        rows.push_back(el(h(text(si.bell ? "! " : si.clients ? "● " : "○ ", ink(si.bell ? c::yellow : si.clients ? c::green : c::overlay0)),
                            text(fit(si.name, name_w), ink(c::text).with_bold()),
                            text(" " + fit(activity(si), act_w), ink(act_c)),
                            text(" " + fit(pretty_cwd(si.cwd), static_cast<std::size_t>(cwd_w)), ink(c::blue)),
                            text(" " + fit(ago(si.created_ms, now_ms), age_w), ink(c::overlay0)),
                            text(" " + fit(si.clients ? std::to_string(si.clients) : "-", cl_w), ink(si.clients ? c::teal : c::overlay0)))));
    }
    return render_to_string_ansi(el(v(std::move(rows))), width) + "\n";
}

}  // namespace zero::ui
