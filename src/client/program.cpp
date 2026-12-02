// The client's pure logic: the prefix key, the tab bar, the panel, the mouse.

#include <algorithm>
#include <charconv>

#include <toe/term/update.hpp>

#include "zero/client/client.hpp"
#include "zero/client/keys.hpp"
#include "zero/term/snapshot.hpp"

namespace zero::client {

namespace {

using Cmd = Client::Cmd;
using Model = Client::Model;
using keys::Key;
using keys::Special;
using ui::Hit;
using ui::PanelMode;

constexpr std::size_t kMaxHeld = 8u << 20;

struct Fx {
    std::vector<Cmd> cmds;
    std::string out;  // terminal bytes, flushed as one frame
    void send(proto::ClientMsg m) { cmds.emplace_back(Send{std::move(m)}); }
    Cmd done(Model& m) {
        if (!out.empty()) cmds.emplace_back(WriteTty{m.outer.frame(std::move(out))});
        if (cmds.empty()) return Cmd::none();
        if (cmds.size() == 1) return std::move(cmds.front());
        return Cmd::batch(std::move(cmds));
    }
};

int session_count(const Model& m) { return static_cast<int>(m.sessions.list.size()); }

int current_index(const Model& m) {
    for (int i = 0; i < session_count(m); ++i)
        if (m.sessions.list[static_cast<std::size_t>(i)].name == m.session) return i;
    return 0;
}

const proto::SessionInfo* session_at(const Model& m, int i) {
    if (i < 0 || i >= session_count(m)) return nullptr;
    return &m.sessions.list[static_cast<std::size_t>(i)];
}

std::string osc_notify(const Model& m, std::string_view title, std::string_view body) {
    std::string t{title}, b{body};
    if (m.notify_style == "99") return "\x1b]99;i=zero:d=0;" + t + "\x1b\\\x1b]99;i=zero:d=1:p=body;" + b + "\x1b\\";
    if (m.notify_style == "777") return "\x1b]777;notify;" + t + ";" + b + "\x1b\\";
    return "\x1b]9;" + t + ": " + b + "\x1b\\";
}

// ── drawing ───────────────────────────────────────────────────────────────

void draw_bar(Model& m, Fx& fx) {
    ui::BarView v;
    v.sessions = &m.sessions;
    v.current = m.session;
    v.active = m.open;
    v.hover = m.hover;
    v.seen = &m.seen;
    v.prefix = m.prefix;
    v.toast = m.toast;
    m.bar_cv = ui::bar(v, m.outer.full().cols);
    fx.out += m.outer.ui_begin();
    if (!m.open) fx.out += m.outer.place_bar();  // (the panel hangs off it: it stays put while open)
    fx.out += m.bar_cv.render(m.outer.bar_row());
    fx.out += m.outer.ui_end();
    m.outer.ack_bar();
}

void clamp_selection(Model& m) {
    const int n = session_count(m);
    m.selected = std::clamp(m.selected, 0, n);  // n = the "new session" row
    const int rows = ui::panel_list_rows(m.panel_h);
    if (m.selected < m.scroll) m.scroll = m.selected;
    if (m.selected >= m.scroll + rows) m.scroll = m.selected - rows + 1;
    m.scroll = std::clamp(m.scroll, 0, std::max(0, n + 1 - rows));
}

void draw_panel(Model& m, Fx& fx) {
    // Like a menu off the bar: drop down below it while the bar floats
    // under short content, open above it once the bar is pinned at the bottom.
    const int pr = m.outer.program_size().rows;
    const int bar = m.outer.bar_row();
    const int below = m.outer.full().rows - 1 - bar, above = bar;
    const int want = ui::panel_height(session_count(m), pr);
    int top, h;
    if (below >= want) top = bar + 1, h = want;
    else if (above >= want || above >= below) h = std::min(want, above), top = bar - h;
    else top = bar + 1, h = below;
    if (top != m.panel_top || h != m.panel_h) {
        // moved or resized: give back the rows it covered
        if (m.panel_h > 0) fx.out += m.outer.restore_rows(m.panel_top, m.panel_top + m.panel_h - 1);
        m.panel_top = top;
        m.panel_h = h;
    }
    clamp_selection(m);
    ui::PanelView v;
    v.sessions = &m.sessions;
    v.current = m.session;
    v.selected = m.selected;
    v.scroll = m.scroll;
    v.hover = m.hover;
    v.mode = m.mode;
    v.target = m.target;
    v.input = m.input;
    v.prefix = m.prefix;
    v.now_ms = m.now_ms;
    m.panel_cv = ui::panel(v, m.outer.full().cols, m.panel_h);
    fx.out += m.panel_cv.render(m.panel_top);
}

/// Redraw everything zero owns on screen.
void draw(Model& m, Fx& fx) {
    if (m.open) {
        fx.out += m.outer.ui_begin();
        draw_panel(m, fx);
        fx.out += m.outer.ui_end();
        fx.out += "\x1b[?25l";  // the panel has the keyboard: no program cursor
    }
    draw_bar(m, fx);
    if (m.open) fx.out += "\x1b[?25l";
}

void toast(Model& m, std::string text, Fx& fx) {
    using namespace std::chrono_literals;
    m.toast = std::move(text);
    fx.cmds.push_back(Cmd::after("toast", 3500ms, Tick{}));
    draw_bar(m, fx);
    if (m.open) fx.out += "\x1b[?25l";
}

// ── the panel ─────────────────────────────────────────────────────────────

void open_panel(Model& m, Fx& fx, PanelMode mode = PanelMode::list) {
    if (!m.open) {
        m.open = true;
        m.selected = current_index(m);
        m.scroll = 0;
        m.panel_h = 0;
        m.hover = {};
        fx.out += m.outer.ui_begin() + m.outer.place_bar() + m.outer.ui_end();  // settle the bar first
        fx.out += "\x1b[?1000l\x1b[?1002l\x1b[?9l\x1b[?1005l\x1b[?1015l\x1b[?1016l\x1b[?1003h\x1b[?1006h";
        fx.send(proto::List{});  // fresh previews
    }
    m.mode = mode;
    m.key_rest.clear();
    draw(m, fx);
}

void close_panel(Model& m, Fx& fx) {
    if (!m.open) return;
    m.open = false;
    m.mode = PanelMode::list;
    m.input.clear();
    m.target = -1;
    m.hover = {};
    fx.out += m.outer.ui_begin();
    fx.out += m.outer.restore_rows(m.panel_top, m.panel_top + m.panel_h - 1);
    fx.out += m.outer.ui_end();
    m.panel_h = 0;
    fx.out += m.outer.program_mouse();  // the mouse back to the program (and the terminal)
    // What the program wrote meanwhile, now that its rows are uncovered.
    if (!m.held_output.empty()) {
        fx.out += m.outer.program(m.held_output);
        m.held_output.clear();
    }
    draw_bar(m, fx);
}

void begin_input(Model& m, PanelMode mode, int target, std::string initial, Fx& fx) {
    m.mode = mode;
    m.target = target;
    m.input = std::move(initial);
    draw(m, fx);
}

void switch_to(Model& m, int i, Fx& fx) {
    const auto* s = session_at(m, i);
    if (!s) return;
    close_panel(m, fx);
    if (s->name != m.session) fx.send(proto::Switch{s->name});
}

/// Act on a clicked (or Enter-ed) target.
void activate(Model& m, ui::Target t, Fx& fx) {
    switch (t.hit) {
        case Hit::logo:
            if (m.open) close_panel(m, fx);
            else open_panel(m, fx);
            break;
        case Hit::tab:
        case Hit::row: switch_to(m, t.index, fx); break;
        case Hit::add:
        case Hit::btn_new:
            if (!m.open) open_panel(m, fx);
            m.selected = session_count(m);
            begin_input(m, PanelMode::input_new, -1, "", fx);
            break;
        case Hit::new_row: begin_input(m, PanelMode::input_new, -1, "", fx); break;
        case Hit::row_rename:
            if (const auto* s = session_at(m, t.index)) begin_input(m, PanelMode::input_rename, t.index, s->name, fx);
            break;
        case Hit::btn_rename:
            if (!m.open) open_panel(m, fx);
            begin_input(m, PanelMode::input_rename, current_index(m), m.session, fx);
            break;
        case Hit::row_close:
            m.mode = PanelMode::confirm_close;
            m.target = t.index;
            draw(m, fx);
            break;
        case Hit::confirm_yes:
            if (const auto* s = session_at(m, t.index)) {
                const std::string name = s->name;
                m.mode = PanelMode::list;
                m.target = -1;
                if (name == m.session) close_panel(m, fx);
                fx.send(proto::Kill{name});
                fx.send(proto::List{});
                toast(m, "closed " + name, fx);
            }
            break;
        case Hit::confirm_no:
            m.mode = PanelMode::list;
            m.target = -1;
            draw(m, fx);
            break;
        case Hit::btn_detach:
            close_panel(m, fx);
            fx.send(proto::Detach{});
            break;
        case Hit::btn_keys:
            m.mode = m.mode == PanelMode::keys ? PanelMode::list : PanelMode::keys;
            draw(m, fx);
            break;
        case Hit::btn_close: close_panel(m, fx); break;
        default: break;
    }
}

void commit_input(Model& m, Fx& fx) {
    std::string name = m.input;
    while (!name.empty() && name.back() == ' ') name.pop_back();
    if (m.mode == PanelMode::input_new) {
        close_panel(m, fx);
        fx.send(proto::Create{name, "", {}});
        return;
    }
    if (m.mode == PanelMode::input_rename) {
        const auto* s = session_at(m, m.target);
        if (s && !name.empty() && name != s->name) {
            fx.send(proto::Rename{s->name, name});
            if (s->name == m.session) m.session = name;
            fx.send(proto::List{});
        }
        m.mode = PanelMode::list;
        m.target = -1;
        draw(m, fx);
    }
}

void edit_line(std::string& s, const Key& k) {
    if (k.special == Special::backspace) {
        while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xc0) == 0x80) s.pop_back();
        if (!s.empty()) s.pop_back();
    } else if (k.ctrl && k.cp == U'u') {
        s.clear();
    } else if (k.ctrl && k.cp == U'w') {
        while (!s.empty() && s.back() == ' ') s.pop_back();
        while (!s.empty() && s.back() != ' ') s.pop_back();
    } else if (!k.ctrl && !k.alt && k.special == Special::none && k.cp >= 0x20 && s.size() < 64) {
        term::append_utf8(s, k.cp);
    }
}

void panel_key(Model& m, const Key& k, Fx& fx) {
    const bool esc = k.special == Special::escape || (k.ctrl && (k.cp == U'c' || k.cp == U'g'));
    if (k.ctrl && k.cp == static_cast<char32_t>(m.prefix)) return close_panel(m, fx);

    if (m.mode == PanelMode::input_new || m.mode == PanelMode::input_rename) {
        if (esc) {
            m.mode = PanelMode::list;
            m.target = -1;
            return draw(m, fx);
        }
        if (k.special == Special::enter) return commit_input(m, fx);
        edit_line(m.input, k);
        return draw(m, fx);
    }
    if (m.mode == PanelMode::confirm_close) {
        if (k.cp == U'y' || k.special == Special::enter) return activate(m, {Hit::confirm_yes, m.target}, fx);
        return activate(m, {Hit::confirm_no, m.target}, fx);
    }
    if (esc) return m.mode == PanelMode::keys ? activate(m, {Hit::btn_keys, -1}, fx) : close_panel(m, fx);

    const int n = session_count(m);
    const int rows = ui::panel_list_rows(m.panel_h);
    m.hover = {};
    if (k.special == Special::up || k.special == Special::backtab || (k.ctrl && (k.cp == U'p' || k.cp == U'k')) || k.cp == U'k') {
        m.selected = (m.selected + n) % (n + 1);
    } else if (k.special == Special::down || k.special == Special::tab || (k.ctrl && (k.cp == U'n' || k.cp == U'j')) || k.cp == U'j') {
        m.selected = (m.selected + 1) % (n + 1);
    } else if (k.special == Special::left) {
        return switch_to(m, (current_index(m) + n - 1) % std::max(n, 1), fx);
    } else if (k.special == Special::right) {
        return switch_to(m, (current_index(m) + 1) % std::max(n, 1), fx);
    } else if (k.special == Special::page_up) {
        m.selected = std::max(0, m.selected - rows);
    } else if (k.special == Special::page_down) {
        m.selected = std::min(n, m.selected + rows);
    } else if (k.special == Special::home) {
        m.selected = 0;
    } else if (k.special == Special::end) {
        m.selected = n;
    } else if (k.special == Special::enter) {
        return activate(m, m.selected == n ? ui::Target{Hit::new_row, -1} : ui::Target{Hit::row, m.selected}, fx);
    } else if (k.cp >= U'1' && k.cp <= U'9' && !k.ctrl && !k.alt) {
        return switch_to(m, static_cast<int>(k.cp - U'1'), fx);
    } else if (k.cp == U'n' || k.cp == U'c' || k.cp == U'+') {
        return activate(m, {Hit::btn_new, -1}, fx);
    } else if (k.cp == U'r' || k.cp == U',') {
        if (m.selected < n) return activate(m, {Hit::row_rename, m.selected}, fx);
    } else if (k.cp == U'x' || k.special == Special::del) {
        if (m.selected < n) return activate(m, {Hit::row_close, m.selected}, fx);
    } else if (k.cp == U'd') {
        return activate(m, {Hit::btn_detach, -1}, fx);
    } else if (k.cp == U'?') {
        return activate(m, {Hit::btn_keys, -1}, fx);
    } else if (k.cp == U'q') {
        return close_panel(m, fx);
    }
    draw(m, fx);
}

// ── the mouse ─────────────────────────────────────────────────────────────

struct Mouse {
    int b = 0, x = 0, y = 0;  // SGR: button code, 1-based column and row
    bool release = false;
    [[nodiscard]] bool motion() const { return b & 32; }
    [[nodiscard]] bool wheel() const { return (b & 64) && !(b & 128); }
    [[nodiscard]] int button() const { return b & 3; }
};

std::optional<Mouse> parse_sgr_mouse(std::string_view seq) {  // "\e[<b;x;yM"
    Mouse ev;
    ev.release = seq.back() == 'm';
    std::string_view p = seq.substr(3, seq.size() - 4);
    int* f[] = {&ev.b, &ev.x, &ev.y};
    for (int k = 0; k < 3; ++k) {
        const auto semi = p.find(';');
        const auto part = p.substr(0, semi);
        if (std::from_chars(part.data(), part.data() + part.size(), *f[k]).ec != std::errc{}) return std::nullopt;
        if (semi == p.npos) {
            if (k < 2) return std::nullopt;
            break;
        }
        p.remove_prefix(semi + 1);
    }
    return ev;
}

ui::Target hit_at(const Model& m, int x1, int y1) {
    const int x = x1 - 1, y = y1 - 1;
    if (y == m.outer.bar_row()) return m.bar_cv.hit(x, 0);
    if (m.open && y >= m.panel_top && y < m.panel_top + m.panel_h) return m.panel_cv.hit(x, y - m.panel_top);
    return {};
}

void panel_mouse(Model& m, const Mouse& ev, Fx& fx) {
    const int y = ev.y - 1;
    const bool in_panel = y >= m.panel_top && y < m.panel_top + m.panel_h;
    const bool on_bar = y == m.outer.bar_row();
    const ui::Target t = hit_at(m, ev.x, ev.y);
    if (ev.wheel()) {
        if (in_panel && m.mode == PanelMode::list) {
            const int n = session_count(m);
            m.selected = std::clamp(m.selected + ((ev.b & 1) ? 1 : -1), 0, n);
            m.hover = {};
            draw(m, fx);
        }
        return;
    }
    if (ev.motion()) {
        if (!(t == m.hover)) {
            m.hover = t;
            draw(m, fx);
        }
        return;
    }
    if (ev.release || ev.button() != 0) return;  // act on a left press
    if (!in_panel && !on_bar) return close_panel(m, fx);  // a click on the program: done here
    if (t.hit == Hit::none || t.hit == Hit::list) return;
    if (t.hit == Hit::row) m.selected = t.index;  // one click opens: no double-click to learn
    activate(m, t, fx);
}

void live_input(Model& m, std::string_view in, Fx& fx);

/// Split panel input into mouse events and key bytes, in order.
void panel_input(Model& m, std::string_view in, Fx& fx) {
    std::string buf = std::exchange(m.key_rest, {});
    buf.append(in);
    std::string_view s = buf;
    std::size_t i = 0;
    while (i < s.size()) {
        const auto ms = s.find("\x1b[<", i);
        const std::string_view keys_part = s.substr(i, ms == s.npos ? s.npos : ms - i);
        if (!keys_part.empty()) {
            std::string rest;
            for (const Key& k : keys::decode(keys_part, rest, false)) {
                panel_key(m, k, fx);
                if (!m.open) return;
            }
            if (!rest.empty() && ms == s.npos) {
                m.key_rest = rest;
                return;
            }
        }
        if (ms == s.npos) break;
        const auto end = s.find_first_of("Mm", ms + 3);
        if (end == s.npos) {
            m.key_rest.assign(s.substr(ms));
            return;
        }
        if (auto ev = parse_sgr_mouse(s.substr(ms, end - ms + 1))) panel_mouse(m, *ev, fx);
        i = end + 1;
        if (!m.open) {
            // The panel closed (a click switched sessions, say): what's left
            // of this read is live input again -- minus mouse stragglers.
            live_input(m, s.substr(i), fx);
            return;
        }
    }
}

// ── live: find the prefix, the bar clicks, forward the rest ───────────────

void run_action(Model& m, keys::Action a, Fx& fx) {
    using A = keys::Action;
    switch (a) {
        case A::switcher: open_panel(m, fx); break;
        case A::detach: fx.send(proto::Detach{}); break;
        case A::create: fx.send(proto::Create{}); break;
        case A::next: fx.send(proto::Cycle{1}); break;
        case A::previous: fx.send(proto::Cycle{-1}); break;
        case A::last: fx.send(proto::Cycle{0}); break;
        case A::rename: activate(m, {Hit::btn_rename, -1}, fx); break;
        case A::kill:
            open_panel(m, fx);
            activate(m, {Hit::row_close, current_index(m)}, fx);
            break;
        case A::redraw:
            fx.send(proto::Redraw{});
            draw_bar(m, fx);
            break;
        case A::help: open_panel(m, fx, PanelMode::keys); break;
    }
}

void live_input(Model& m, std::string_view in, Fx& fx) {
    std::string out;
    const bool sgr_mouse = m.outer.program_wants_mouse() && m.outer.screen().mouse_sgr() &&
                           m.outer.screen().mouse_encoding() != 1016;
    std::size_t i = 0;
    while (i < in.size()) {
        if (m.armed) {
            std::string rest;
            const auto ks = keys::decode(in.substr(i), rest, true);
            if (ks.empty()) break;
            m.armed = false;
            const Key k = ks.front();
            std::size_t used = in.size() - i - rest.size();
            for (std::size_t len = 1; len <= in.size() - i; ++len) {
                std::string r2;
                if (keys::decode(in.substr(i, len), r2, true).size() == 1 && r2.empty()) {
                    used = len;
                    break;
                }
            }
            i += used;
            if (k.ctrl && k.cp == static_cast<char32_t>(m.prefix)) {
                out += keys::prefix_bytes(m.prefix);
                continue;
            }
            if (k.special == Special::escape) continue;
            if (!out.empty()) fx.send(proto::Input{std::exchange(out, {})});
            if (k.cp >= U'1' && k.cp <= U'9' && !k.ctrl) {
                switch_to(m, static_cast<int>(k.cp - U'1'), fx);
            } else if (auto a = keys::lookup(k.cp)) {
                run_action(m, *a, fx);
            } else {
                open_panel(m, fx);  // an unknown key: show what there is
            }
            if (m.open) return panel_input(m, in.substr(i), fx);
            continue;
        }
        const std::string_view rest = in.substr(i);
        if (rest.starts_with("\x1b[200~")) m.in_paste = true;
        if (rest.starts_with("\x1b[201~")) m.in_paste = false;
        // The program has the mouse (SGR): a click on the bar row is ours.
        // The program does NOT have the mouse: a mouse report can only be a
        // straggler from the panel (the release of the click that closed
        // it) -- never hand it to the program as typing.
        if (rest.starts_with("\x1b[<") && !sgr_mouse) {
            const auto end = rest.find_first_of("Mm", 3);
            if (end != rest.npos && parse_sgr_mouse(rest.substr(0, end + 1)) && !m.outer.program_wants_mouse()) {
                i += end + 1;
                continue;
            }
        }
        if (sgr_mouse && rest.starts_with("\x1b[<")) {
            const auto end = rest.find_first_of("Mm", 3);
            if (end != rest.npos) {
                const auto seq = rest.substr(0, end + 1);
                if (auto ev = parse_sgr_mouse(seq); ev && ev->y - 1 == m.outer.bar_row()) {
                    if (!ev->release && !ev->motion() && !ev->wheel() && ev->button() == 0) {
                        if (!out.empty()) fx.send(proto::Input{std::exchange(out, {})});
                        activate(m, hit_at(m, ev->x, ev->y), fx);
                        if (m.open) return panel_input(m, in.substr(i + seq.size()), fx);
                    }
                    i += seq.size();
                    continue;
                }
                out.append(seq);
                i += seq.size();
                continue;
            }
        }
        if (!m.in_paste) {
            if (const std::size_t n = keys::match_prefix(rest, m.prefix)) {
                i += n;
                m.armed = true;
                continue;
            }
        }
        out.push_back(in[i++]);
    }
    if (!out.empty()) fx.send(proto::Input{std::move(out)});
}

/// Program output, live: pass it through the outer terminal, redraw the bar
/// if the program wrote over it.
void program_output(Model& m, std::string_view bytes, Fx& fx) {
    if (m.open) {
        m.held_output.append(bytes);
        if (m.held_output.size() > kMaxHeld) close_panel(m, fx);  // don't sit on megabytes
        return;
    }
    fx.out += m.outer.program(bytes);
    if (m.outer.bar_damaged()) draw_bar(m, fx);
}

}  // namespace

// ── update ────────────────────────────────────────────────────────────────

Cmd Client::update(Model& m, Stdin s) {
    m.now_ms = s.now_ms;
    Fx fx;
    if (m.open) panel_input(m, s.bytes, fx);
    else live_input(m, s.bytes, fx);
    if (!m.key_rest.empty()) {
        using namespace std::chrono_literals;
        fx.cmds.push_back(Cmd::after("esc", 25ms, EscTimeout{}));
    }
    return fx.done(m);
}

Cmd Client::update(Model& m, EscTimeout) {
    Fx fx;
    if (m.key_rest.empty() || !m.open) return Cmd::none();
    std::string rest;
    for (const Key& k : keys::decode(std::exchange(m.key_rest, {}), rest, true)) {
        panel_key(m, k, fx);
        if (!m.open) break;
    }
    return fx.done(m);
}

Cmd Client::update(Model& m, Tick) {
    Fx fx;
    if (!m.toast.empty()) {
        m.toast.clear();
        draw_bar(m, fx);
        if (m.open) fx.out += "\x1b[?25l";
    }
    return fx.done(m);
}

Cmd Client::update(Model& m, FromServer f) {
    m.now_ms = f.now_ms;
    Fx fx;
    std::visit(
        [&]<class T>(T& msg) {
            if constexpr (std::is_same_v<T, proto::Output>) {
                program_output(m, msg.bytes, fx);
            } else if constexpr (std::is_same_v<T, proto::Attached>) {
                const bool switched = !m.session.empty() && m.session != msg.name;
                m.session = msg.name;
                m.outer.reset_session();
                if (switched) toast(m, "→ " + msg.name, fx);
            } else if constexpr (std::is_same_v<T, proto::Sessions>) {
                m.sessions = std::move(msg);
                for (const auto& s : m.sessions.list)
                    if (s.name == m.session) m.seen[s.name] = s.active_ms;
                if (m.open && m.sessions.list.empty()) close_panel(m, fx);
                draw(m, fx);
            } else if constexpr (std::is_same_v<T, proto::Notice>) {
                if (msg.level != proto::Level::info || msg.session != m.session)
                    fx.out += osc_notify(m, msg.session.empty() ? "zero" : "zero · " + msg.session, msg.text);
                toast(m, msg.text, fx);
            } else if constexpr (std::is_same_v<T, proto::Bye>) {
                if (m.open) close_panel(m, fx);
                std::string bye = fx.out.empty() ? std::string{} : m.outer.frame(std::exchange(fx.out, {}));
                fx.cmds.emplace_back(Farewell{msg.reason, bye + m.outer.detach()});
                fx.cmds.push_back(Cmd::quit(0));
            }
        },
        f.msg);
    return fx.done(m);
}

Cmd Client::update(Model& m, Winch w) {
    if (w.size == m.outer.full() || w.size.cols < 10 || w.size.rows < 4) return Cmd::none();
    Fx fx;
    const bool was_open = m.open;
    if (was_open) {
        m.open = false;  // the server repaints the program rows; no restore needed
        m.panel_h = 0;
        fx.out += m.outer.program_mouse();
    }
    fx.out += m.outer.resize(w.size);
    if (!m.held_output.empty()) {
        fx.out += m.outer.program(m.held_output);
        m.held_output.clear();
    }
    fx.send(proto::Resize{m.outer.program_size()});
    fx.send(proto::Redraw{});
    draw_bar(m, fx);
    return fx.done(m);
}

Cmd Client::update(Model& m, ServerLost l) {
    Fx fx;
    if (m.open) close_panel(m, fx);
    std::string bye = fx.out.empty() ? std::string{} : m.outer.frame(std::exchange(fx.out, {}));
    fx.cmds.emplace_back(Farewell{"lost the server: " + l.why, bye + m.outer.detach()});
    fx.cmds.push_back(Cmd::quit(1));
    return fx.done(m);
}

}  // namespace zero::client
