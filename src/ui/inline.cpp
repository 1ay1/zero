// zero's UI, drawn cell by cell. Catppuccin Mocha.

#include "zero/ui/inline.hpp"

#include <algorithm>
#include <cstdlib>

#include <toe/term/width.hpp>

#include "zero/client/keys.hpp"

namespace zero::ui {

namespace {

namespace c {
constexpr std::uint32_t crust = 0x11111b, mantle = 0x181825, base = 0x1e1e2e, surface0 = 0x313244,
                        surface1 = 0x45475a, surface2 = 0x585b70, overlay0 = 0x6c7086, overlay1 = 0x7f849c,
                        subtext0 = 0xa6adc8, subtext1 = 0xbac2de, text = 0xcdd6f4, mauve = 0xcba6f7,
                        lavender = 0xb4befe, blue = 0x89b4fa, teal = 0x94e2d5, green = 0xa6e3a1,
                        yellow = 0xf9e2af, peach = 0xfab387, red = 0xf38ba8, pink = 0xf5c2e7;
}  // namespace c

constexpr Style S(std::uint32_t fg, std::uint32_t bg, bool bold = false) { return Style{fg, bg, bold}; }

// Decode one UTF-8 codepoint; returns bytes consumed (>= 1).
std::size_t decode(std::string_view s, std::size_t i, char32_t& cp) {
    const auto b = static_cast<unsigned char>(s[i]);
    std::size_t n = b < 0x80 ? 1 : (b >> 5) == 6 ? 2 : (b >> 4) == 14 ? 3 : (b >> 3) == 30 ? 4 : 1;
    if (i + n > s.size()) n = 1;
    if (n == 1) {
        cp = b < 0x80 ? b : U'\uFFFD';
        return 1;
    }
    cp = b & (0x7f >> n);
    for (std::size_t k = 1; k < n; ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3f);
    return n;
}

void put_utf8(std::string& out, char32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

int cp_width(char32_t cp) {
    const int w = toe::term::codepoint_width(cp);
    return w <= 0 ? 0 : w;
}

/// Cut `s` to `w` cells with an ellipsis.
std::string fit(std::string_view s, int w) {
    if (w <= 0) return {};
    if (text_width(s) <= w) return std::string(s);
    std::string out;
    int used = 0;
    for (std::size_t i = 0; i < s.size();) {
        char32_t cp;
        const std::size_t n = decode(s, i, cp);
        const int cw = cp_width(cp);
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

/// What a session is doing, in one word.
std::string activity(const proto::SessionInfo& s) {
    if (!is_shell(s.program)) return s.program;
    return s.running ? "running" : "shell";
}

}  // namespace

// ── canvas ────────────────────────────────────────────────────────────────

int text_width(std::string_view s) {
    int w = 0;
    for (std::size_t i = 0; i < s.size();) {
        char32_t cp;
        i += decode(s, i, cp);
        w += cp_width(cp);
    }
    return w;
}

Canvas::Canvas(int w, int h, Style fill)
    : w_{std::max(w, 0)}, h_{std::max(h, 0)},
      cells_(static_cast<std::size_t>(w_ * h_), Cell{U' ', 1, fill}),
      hits_(static_cast<std::size_t>(w_ * h_)) {}

int Canvas::text(int x, int y, std::string_view s, Style st, Target t, int max_x) {
    if (y < 0 || y >= h_) return x;
    if (max_x < 0 || max_x > w_) max_x = w_;
    for (std::size_t i = 0; i < s.size();) {
        char32_t cp;
        i += decode(s, i, cp);
        const int cw = cp_width(cp);
        if (cw == 0) continue;
        if (x + cw > max_x) break;
        if (x >= 0) {
            auto& cell = cells_[static_cast<std::size_t>(y * w_ + x)];
            cell = {cp, static_cast<std::uint8_t>(cw), st};
            hits_[static_cast<std::size_t>(y * w_ + x)] = t;
            if (cw == 2) {
                cells_[static_cast<std::size_t>(y * w_ + x + 1)] = {U' ', 0, st};
                hits_[static_cast<std::size_t>(y * w_ + x + 1)] = t;
            }
        }
        x += cw;
    }
    return x;
}

void Canvas::fill(int x, int y, int w, Style st, Target t) {
    if (y < 0 || y >= h_) return;
    for (int i = std::max(x, 0); i < std::min(x + w, w_); ++i) {
        cells_[static_cast<std::size_t>(y * w_ + i)] = {U' ', 1, st};
        hits_[static_cast<std::size_t>(y * w_ + i)] = t;
    }
}

void Canvas::hit_rect(int x, int y, int w, int h, Target t) {
    for (int r = std::max(y, 0); r < std::min(y + h, h_); ++r)
        for (int i = std::max(x, 0); i < std::min(x + w, w_); ++i) hits_[static_cast<std::size_t>(r * w_ + i)] = t;
}

Target Canvas::hit(int x, int y) const {
    if (x < 0 || y < 0 || x >= w_ || y >= h_) return {};
    return hits_[static_cast<std::size_t>(y * w_ + x)];
}

std::string Canvas::render(int row0) const {
    std::string out;
    out.reserve(static_cast<std::size_t>(w_ * h_) * 6);
    const auto sgr = [&](const Style& s) {
        out += "\x1b[0";
        if (s.bold) out += ";1";
        if (s.dim) out += ";2";
        if (s.italic) out += ";3";
        if (s.underline) out += ";4";
        out += ";38;2;" + std::to_string(s.fg >> 16) + ";" + std::to_string((s.fg >> 8) & 255) + ";" +
               std::to_string(s.fg & 255);
        out += ";48;2;" + std::to_string(s.bg >> 16) + ";" + std::to_string((s.bg >> 8) & 255) + ";" +
               std::to_string(s.bg & 255) + "m";
    };
    for (int y = 0; y < h_; ++y) {
        out += "\x1b[" + std::to_string(row0 + y + 1) + ";1H";
        const Style* cur = nullptr;
        for (int x = 0; x < w_; ++x) {
            const auto& cell = cells_[static_cast<std::size_t>(y * w_ + x)];
            if (cell.width == 0) continue;
            if (!cur || !(*cur == cell.st)) {
                sgr(cell.st);
                cur = &cell.st;
            }
            put_utf8(out, cell.cp);
        }
    }
    out += "\x1b[0m";
    return out;
}

// ── the bar ───────────────────────────────────────────────────────────────
//
//  ⚡ zero  1 work •  2 api ·nvim  3 logs !  ＋                ⌃B menu   14:32
//
Canvas bar(const BarView& v, int width) {
    Canvas cv(width, 1, S(c::subtext0, c::mantle));
    const auto hov = [&](Target t) { return v.active && v.hover == t; };

    // logo: opens the panel (and closes it, when open)
    const Target logo{Hit::logo, -1};
    Style lst = S(c::crust, hov(logo) ? c::pink : c::mauve, true);
    int x = cv.text(0, 0, v.active ? " ⚡ zero ✕ " : " ⚡ zero ", lst, logo);
    x = cv.text(x, 0, " ", S(c::text, c::mantle));

    // right side, measured first so the tabs know how much room they have
    std::string right;
    std::vector<std::pair<std::string, Style>> rparts;
    if (!v.toast.empty()) {
        rparts.push_back({" " + std::string(v.toast) + " ", S(c::crust, c::yellow, true)});
        rparts.push_back({" ", S(c::text, c::mantle)});
    }
    if (v.active) {
        rparts.push_back({"↹ ←→", S(c::subtext1, c::mantle, true)});
        rparts.push_back({" tabs  ", S(c::overlay1, c::mantle)});
        rparts.push_back({"esc", S(c::subtext1, c::mantle, true)});
        rparts.push_back({" close ", S(c::overlay1, c::mantle)});
    } else {
        std::string key = std::string(" ⌃") + static_cast<char>(v.prefix - 32) + " ";
        rparts.push_back({key, S(c::text, c::surface1, true)});
        rparts.push_back({" menu ", S(c::overlay1, c::mantle)});
    }
    if (!v.clock.empty()) rparts.push_back({"  " + std::string(v.clock) + " ", S(c::overlay0, c::mantle)});
    int rw = 0;
    for (auto& [s, _] : rparts) rw += text_width(s);
    const int tabs_end = width - rw - 1;

    // tabs
    const auto& list = v.sessions ? v.sessions->list : std::vector<proto::SessionInfo>{};
    int cur_idx = 0;
    for (int i = 0; i < static_cast<int>(list.size()); ++i)
        if (list[static_cast<std::size_t>(i)].name == v.current) cur_idx = i;

    struct Tab { int i; std::string num, name, extra; Style extra_st; };
    std::vector<Tab> tabs;
    for (int i = 0; i < static_cast<int>(list.size()); ++i) {
        const auto& s = list[static_cast<std::size_t>(i)];
        Tab t{i, std::to_string(i + 1), s.name, {}, {}};
        const bool cur = s.name == v.current;
        const auto seen = v.seen ? v.seen->find(s.name) : decltype(v.seen->begin()){};
        const bool fresh = !cur && v.seen && (seen == v.seen->end() || s.active_ms > seen->second);
        if (s.bell && !cur) {
            t.extra = " !";
            t.extra_st = S(c::yellow, 0, true);
        } else if (!is_shell(s.program)) {
            t.extra = " ·" + s.program;
            t.extra_st = S(c::peach, 0);
        } else if (fresh) {
            t.extra = " •";
            t.extra_st = S(c::teal, 0, true);
        }
        tabs.push_back(std::move(t));
    }
    const auto tab_width = [](const Tab& t) { return 1 + text_width(t.num) + 1 + text_width(t.name) + text_width(t.extra) + 1; };
    // Show as many as fit, keeping the current one in view.
    int first = 0, last = static_cast<int>(tabs.size());
    const int add_w = 4, more_w = 4;
    const auto fits = [&](int a, int b) {
        int w = x + add_w + (a > 0 ? more_w : 0) + (b < static_cast<int>(tabs.size()) ? more_w : 0);
        for (int i = a; i < b; ++i) w += tab_width(tabs[static_cast<std::size_t>(i)]) + 1;
        return w <= tabs_end;
    };
    while (last > first && !fits(first, last)) {
        if (cur_idx - first > last - 1 - cur_idx) ++first;
        else --last;
    }
    if (first > 0) x = cv.text(x, 0, " ‹" + std::to_string(first) + " ", S(c::overlay0, c::mantle), Target{Hit::tab, first - 1});
    for (int k = first; k < last; ++k) {
        const Tab& t = tabs[static_cast<std::size_t>(k)];
        const bool cur = t.i == cur_idx;
        const Target tg{Hit::tab, t.i};
        const std::uint32_t bg = cur ? c::surface1 : hov(tg) ? c::surface0 : c::mantle;
        const int x0 = x;
        x = cv.text(x, 0, " ", S(c::text, bg), tg);
        x = cv.text(x, 0, t.num, S(cur ? c::mauve : c::overlay0, bg, cur), tg);
        x = cv.text(x, 0, " ", S(c::text, bg), tg);
        x = cv.text(x, 0, t.name, S(cur ? c::text : c::subtext0, bg, cur), tg);
        if (!t.extra.empty()) x = cv.text(x, 0, t.extra, Style{t.extra_st.fg, bg, t.extra_st.bold}, tg);
        x = cv.text(x, 0, " ", S(c::text, bg), tg);
        if (cur) cv.fill(x0, 0, 0, S(c::text, bg));  // (current tab is styled by its background)
        x = cv.text(x, 0, " ", S(c::text, c::mantle));
    }
    if (last < static_cast<int>(tabs.size()))
        x = cv.text(x, 0, " " + std::to_string(static_cast<int>(tabs.size()) - last) + "› ", S(c::overlay0, c::mantle),
                    Target{Hit::tab, last});
    const Target add{Hit::add, -1};
    cv.text(x, 0, " ＋ ", S(c::green, hov(add) ? c::surface0 : c::mantle, true), add);

    // right side
    int rx = width - rw;
    for (auto& [s, st] : rparts) rx = cv.text(rx, 0, s, st, v.active ? Target{} : Target{Hit::logo, -1});
    return cv;
}

// ── the panel ─────────────────────────────────────────────────────────────

int panel_height(int sessions, int program_rows) {
    const int want = 2 + sessions + 1 + 1;  // borders, rows, "new", spacer
    const int cap = std::max(7, program_rows * 3 / 5);
    return std::clamp(want, 7, std::min(cap, program_rows));
}

int panel_list_rows(int height) { return std::max(1, height - 2); }

Canvas panel(const PanelView& v, int width, int height) {
    const Style bg = S(c::text, c::base);
    Canvas cv(width, height, bg);
    const auto& list = v.sessions ? v.sessions->list : std::vector<proto::SessionInfo>{};
    const int n = static_cast<int>(list.size());
    const auto hov = [&](Target t) { return v.hover == t; };
    const Style border = S(c::surface2, c::base);

    // frame
    const int W = width, H = height;
    cv.text(0, 0, "╭", border);
    cv.text(W - 1, 0, "╮", border);
    cv.text(0, H - 1, "╰", border);
    cv.text(W - 1, H - 1, "╯", border);
    for (int x = 1; x < W - 1; ++x) {
        cv.text(x, 0, "─", border);
        cv.text(x, H - 1, "─", border);
    }
    for (int y = 1; y < H - 1; ++y) {
        cv.text(0, y, "│", border);
        cv.text(W - 1, y, "│", border);
    }
    // title
    int tx = cv.text(2, 0, " ⚡ zero ", S(c::crust, c::mauve, true));
    tx = cv.text(tx, 0, v.mode == PanelMode::keys ? " keys " : " sessions ", S(c::subtext1, c::base, true));
    {
        const std::string info = " " + std::to_string(n) + (n == 1 ? " session " : " sessions ");
        const Target close{Hit::btn_close, -1};
        const int cw = 5;
        cv.text(W - 2 - cw - text_width(info), 0, info, S(c::overlay1, c::base));
        cv.text(W - 2 - cw, 0, "  ✕  ", S(hov(close) ? c::crust : c::overlay1, hov(close) ? c::red : c::base, true), close);
    }

    // buttons on the bottom border
    {
        struct B { const char* label; Hit h; std::uint32_t accent; };
        const B buttons[] = {{" ＋ New ", Hit::btn_new, c::green},
                             {" ✎ Rename ", Hit::btn_rename, c::blue},
                             {" ⏏ Detach ", Hit::btn_detach, c::peach},
                             {v.mode == PanelMode::keys ? " ☰ Sessions " : " ⌨ Keys ", Hit::btn_keys, c::lavender}};
        int bx = 2;
        for (const auto& b : buttons) {
            const Target t{b.h, -1};
            const bool hv = hov(t);
            bx = cv.text(bx, H - 1, b.label, S(hv ? c::crust : b.accent, hv ? b.accent : c::surface0, true), t);
            bx = cv.text(bx, H - 1, " ", border);
        }
        const std::string hint = " ↑↓ move  ↵ open  esc close ";
        if (bx + text_width(hint) + 2 < W) cv.text(W - 2 - text_width(hint), H - 1, hint, S(c::overlay0, c::base));
    }

    const int inner_w = W - 2;
    const int rows = panel_list_rows(H);

    if (v.mode == PanelMode::keys) {
        int y = 1;
        const std::string pk = std::string("⌃") + static_cast<char>(v.prefix - 32);
        const auto line = [&](std::string k, std::string_view what) {
            if (y >= H - 1) return;
            int x = cv.text(3, y, pad(k, 12), S(c::mauve, c::base, true));
            cv.text(x, y, what, S(c::text, c::base), {}, W - 2);
            ++y;
        };
        for (const auto& b : keys::bindings()) {
            std::string ks = pk + " ";
            bool first = true;
            for (char k : b.keys) {
                if (k == ' ') continue;
                if (!first) ks += "/";
                ks += k;
                first = false;
            }
            line(ks, b.help);
        }
        line(pk + " 1-9", "jump to that session");
        line(pk + " " + pk, "send " + pk + " to the program");
        if (y < H - 1)
            cv.text(3, y, "scroll and select with your terminal: zero never takes the wheel", S(c::overlay0, c::base, false), {}, W - 2);
        return cv;
    }

    // list (left) and preview (right)
    const bool with_preview = inner_w >= 88;
    const int list_w = with_preview ? inner_w * 55 / 100 : inner_w;
    const int px = 1 + list_w;  // preview separator column
    cv.hit_rect(1, 1, list_w, rows, Target{Hit::list, -1});

    const int name_w = std::clamp(list_w / 4, 8, 22), act_w = std::clamp(list_w / 7, 6, 12), age_w = 4;
    const int act_x = 1 + 4 + name_w + 1, cwd_x = act_x + act_w + 1;
    for (int r = 0; r < rows; ++r) {
        const int i = v.scroll + r;
        const int y = 1 + r;
        if (i > n) break;
        const bool sel = i == v.selected;
        if (i == n) {  // "＋ New session" (or its input field)
            const Target t{Hit::new_row, -1};
            if (v.mode == PanelMode::input_new) {
                cv.fill(1, y, list_w, S(c::text, c::surface0));
                int x = cv.text(2, y, "＋ ", S(c::green, c::surface0, true));
                x = cv.text(x, y, v.input, S(c::text, c::surface0, true), Target{Hit::input, -1}, 1 + list_w - 2);
                cv.text(x, y, "▏", S(c::mauve, c::surface0));
                const std::string hint = "↵ create  esc cancel ";
                cv.text(1 + list_w - text_width(hint), y, hint, S(c::overlay1, c::surface0));
            } else {
                const std::uint32_t rb = sel ? c::surface0 : hov(t) ? c::mantle : c::base;
                cv.fill(1, y, list_w, S(c::text, rb), t);
                cv.text(1, y, sel ? "▌" : " ", S(c::mauve, rb), t);
                int x = cv.text(3, y, "＋ ", S(c::green, rb, true), t);
                cv.text(x, y, "New session", S(sel ? c::text : c::subtext0, rb), t);
            }
            continue;
        }
        const auto& s = list[static_cast<std::size_t>(i)];
        const bool cur = s.name == v.current;
        const Target t{Hit::row, i};
        const bool hv = hov(t) || hov(Target{Hit::row_rename, i}) || hov(Target{Hit::row_close, i});
        const std::uint32_t rb = sel ? c::surface0 : hv ? c::mantle : c::base;

        if (v.mode == PanelMode::confirm_close && v.target == i) {
            cv.fill(1, y, list_w, S(c::text, c::surface0));
            int x = cv.text(2, y, " Close ", S(c::crust, c::red, true));
            x = cv.text(x, y, " " + fit(s.name, name_w) + "?  ", S(c::red, c::surface0, true));
            const Target yes{Hit::confirm_yes, i}, no{Hit::confirm_no, i};
            x = cv.text(x, y, " Close ", S(hov(yes) ? c::crust : c::red, hov(yes) ? c::red : c::surface1, true), yes);
            x = cv.text(x, y, " ", S(c::text, c::surface0));
            cv.text(x, y, " Keep ", S(hov(no) ? c::crust : c::text, hov(no) ? c::text : c::surface1, true), no);
            continue;
        }
        if (v.mode == PanelMode::input_rename && v.target == i) {
            cv.fill(1, y, list_w, S(c::text, c::surface0));
            int x = cv.text(2, y, "✎ ", S(c::blue, c::surface0, true));
            x = cv.text(x, y, v.input, S(c::text, c::surface0, true), Target{Hit::input, -1}, 1 + list_w - 2);
            cv.text(x, y, "▏", S(c::mauve, c::surface0));
            const std::string hint = "↵ save  esc cancel ";
            cv.text(1 + list_w - text_width(hint), y, hint, S(c::overlay1, c::surface0));
            continue;
        }

        cv.fill(1, y, list_w, S(c::text, rb), t);
        cv.text(1, y, sel ? "▌" : " ", S(c::mauve, rb), t);
        const char* dot = s.bell && !cur ? "!" : s.clients ? "●" : "○";
        const std::uint32_t dot_c = s.bell && !cur ? c::yellow : cur ? c::green : s.clients ? c::teal : c::overlay0;
        cv.text(3, y, dot, S(dot_c, rb, true), t);
        cv.text(5, y, fit(s.name, name_w), S(cur ? c::green : c::text, rb, sel || cur), t);
        const std::uint32_t ac = s.alt_screen ? c::peach : s.running ? c::yellow : c::overlay1;
        cv.text(act_x, y, fit(activity(s), act_w), S(ac, rb), t);
        const bool tools = sel || hv;
        const int tools_w = tools ? 7 : 0;
        const int age_x = 1 + list_w - age_w - tools_w - 1;
        const int cwd_w = std::max(0, age_x - 2 - cwd_x);
        cv.text(cwd_x, y, fit(pretty_cwd(s.cwd), cwd_w), S(c::blue, rb), t);
        const std::string age = ago(s.active_ms, v.now_ms);
        cv.text(age_x + std::max(0, age_w - text_width(age)), y, age, S(c::overlay0, rb), t);
        if (tools) {
            const Target rn{Hit::row_rename, i}, cl{Hit::row_close, i};
            int x = 1 + list_w - tools_w;
            x = cv.text(x, y, " ✎ ", S(hov(rn) ? c::crust : c::blue, hov(rn) ? c::blue : rb, true), rn);
            cv.text(x, y, " ✕ ", S(hov(cl) ? c::crust : c::red, hov(cl) ? c::red : rb, true), cl);
        }
    }
    // scroll hints
    if (v.scroll > 0) cv.text(1 + list_w - 2, 1, "▲", S(c::overlay0, c::base));
    if (v.scroll + rows < n + 1) cv.text(1 + list_w - 2, rows, "▼", S(c::overlay0, c::base));

    if (with_preview) {
        for (int y = 1; y < H - 1; ++y) cv.text(px, y, "│", S(c::surface0, c::base));
        const int pw = W - 2 - px - 1;
        const int show = v.hover.hit == Hit::row || v.hover.hit == Hit::row_rename || v.hover.hit == Hit::row_close
                             ? v.hover.index
                             : v.selected;
        if (show >= 0 && show < n) {
            const auto& s = list[static_cast<std::size_t>(show)];
            int x = cv.text(px + 2, 1, fit(s.name, pw / 2), S(c::text, c::base, true));
            if (!s.title.empty()) cv.text(x, 1, " · " + fit(s.title, pw - (x - px) - 4), S(c::overlay1, c::base), {}, W - 2);
            const int lines = H - 3;
            const int from = std::max(0, static_cast<int>(s.preview.size()) - lines);
            for (int k = from, y = 2; k < static_cast<int>(s.preview.size()) && y < H - 1; ++k, ++y)
                cv.text(px + 2, y, fit(s.preview[static_cast<std::size_t>(k)], pw - 1), S(c::subtext0, c::base), {}, W - 2);
            if (s.preview.empty()) cv.text(px + 2, 2, "(empty)", S(c::overlay0, c::base, false));
        } else {
            cv.text(px + 2, 1, "a fresh shell", S(c::text, c::base, true));
            cv.text(px + 2, 2, "in the current directory", S(c::overlay1, c::base));
        }
    }
    return cv;
}

}  // namespace zero::ui
