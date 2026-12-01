// The client's pure logic: the prefix key, the overlay state machine, and
// what to do with each thing the server says.

#include <algorithm>

#include "zero/client/client.hpp"
#include "zero/client/keys.hpp"
#include "zero/term/snapshot.hpp"
#include "zero/ui/overlay.hpp"

namespace zero::client {

namespace {

using Cmd = Client::Cmd;
using Model = Client::Model;
using keys::Key;
using keys::Special;

constexpr std::size_t kMaxHeld = 8u << 20;

struct Fx {
    std::vector<Cmd> cmds;
    void tty(std::string b) {
        if (!b.empty()) cmds.emplace_back(WriteTty{std::move(b)});
    }
    void send(proto::ClientMsg m) { cmds.emplace_back(Send{std::move(m)}); }
    Cmd done() {
        if (cmds.empty()) return Cmd::none();
        if (cmds.size() == 1) return std::move(cmds.front());
        return Cmd::batch(std::move(cmds));
    }
};

const proto::SessionInfo* current(const Model& m) {
    for (const auto& s : m.sessions.list)
        if (s.name == m.session) return &s;
    return nullptr;
}

std::string osc_notify(const Model& m, std::string_view title, std::string_view body) {
    std::string t{title}, b{body};
    if (m.notify_style == "99") return "\x1b]99;i=zero:d=0;" + t + "\x1b\\\x1b]99;i=zero:d=1:p=body;" + b + "\x1b\\";
    if (m.notify_style == "777") return "\x1b]777;notify;" + t + ";" + b + "\x1b\\";
    return "\x1b]9;" + t + ": " + b + "\x1b\\";
}

// ── overlays ──────────────────────────────────────────────────────────────

std::string render(const Model& m) {
    return std::visit(
        [&]<class S>(const S& s) -> std::string {
            if constexpr (std::is_same_v<S, Switcher>) {
                return ui::switcher({.sessions = m.sessions,
                                     .current = m.session,
                                     .query = s.query,
                                     .selected = s.selected,
                                     .confirm_kill = s.confirm_kill,
                                     .notice = s.notice,
                                     .prefix = m.prefix,
                                     .now_ms = m.now_ms},
                                    m.size);
            } else if constexpr (std::is_same_v<S, Help>) {
                return ui::help(m.size, m.prefix);
            } else if constexpr (std::is_same_v<S, Prompt>) {
                return s.kind == Prompt::Kind::rename
                           ? ui::prompt("rename", "new name:", s.value, m.size, false)
                           : ui::prompt("kill", "kill " + m.session + "? type y:", s.value, m.size, true);
            } else {
                return {};
            }
        },
        m.overlay);
}

/// Put an overlay up. On the primary screen, switch to the alternate screen
/// first so the session's screen and scrollback stay exactly as they were.
void open(Model& m, Overlay o, Fx& fx) {
    const bool was_live = std::holds_alternative<Live>(m.overlay) || std::holds_alternative<Waiting>(m.overlay);
    m.overlay = std::move(o);
    m.key_rest.clear();
    if (was_live) {
        const auto* s = current(m);
        m.overlay_on_alt = !(s && s->alt_screen);
        if (m.overlay_on_alt) fx.tty("\x1b[?1049h");
    }
    fx.tty(render(m));
}

/// Take the overlay down and give the screen back to the session.
/// `resume`: replay held output and repaint; false when switching away.
void close(Model& m, bool resume, Fx& fx) {
    m.overlay = Live{};
    m.key_rest.clear();
    std::string out = "\x1b[0m";
    if (m.overlay_on_alt) out += "\x1b[?1049l";
    m.overlay_on_alt = false;
    if (resume && !m.held_overflow) out += m.held;
    m.held.clear();
    fx.tty(std::move(out));
    if (resume) fx.send(proto::Redraw{});  // restores cursor/visibility, repaints over a full-screen program
    m.held_overflow = false;
}

void run_action(Model& m, keys::Action a, Fx& fx) {
    using A = keys::Action;
    using N = Waiting::Next;
    auto wait_for = [&](N next) {
        m.overlay = Waiting{next};
        fx.send(proto::List{});
    };
    switch (a) {
        case A::switcher: wait_for(N::switcher); break;
        case A::detach: fx.send(proto::Detach{}); break;
        case A::create: fx.send(proto::Create{}); break;
        case A::next: fx.send(proto::Cycle{1}); break;
        case A::previous: fx.send(proto::Cycle{-1}); break;
        case A::last: fx.send(proto::Cycle{0}); break;
        case A::rename: wait_for(N::rename); break;
        case A::kill: wait_for(N::kill); break;
        case A::redraw: fx.send(proto::Redraw{}); break;
        case A::help: wait_for(N::help); break;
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
    } else if (!k.ctrl && !k.alt && k.special == Special::none && k.cp >= 0x20) {
        term::append_utf8(s, k.cp);
    }
}

/// One key while an overlay is up.
void overlay_key(Model& m, const Key& k, Fx& fx) {
    const bool esc = k.special == Special::escape || (k.ctrl && (k.cp == U'c' || k.cp == U'g'));

    if (std::holds_alternative<Help>(m.overlay)) return close(m, true, fx);

    if (auto* p = std::get_if<Prompt>(&m.overlay)) {
        if (esc) return close(m, true, fx);
        if (k.special == Special::enter) {
            const Prompt pr = *p;
            if (pr.kind == Prompt::Kind::rename) {
                if (!pr.value.empty() && pr.value != m.session) fx.send(proto::Rename{"", pr.value});
                if (!pr.value.empty()) m.session = pr.value;
                return close(m, true, fx);
            }
            const bool yes = pr.value == "y" || pr.value == "yes";
            close(m, !yes, fx);
            if (yes) fx.send(proto::Kill{});
            return;
        }
        edit_line(p->value, k);
        if (p->kind == Prompt::Kind::kill && (p->value == "y" || p->value == "n")) {
            const bool yes = p->value == "y";
            close(m, !yes, fx);
            if (yes) fx.send(proto::Kill{});
            return;
        }
        return fx.tty(render(m));
    }

    auto* sw = std::get_if<Switcher>(&m.overlay);
    if (!sw) return;
    const auto rs = ui::rows(m.sessions, m.session, sw->query);
    const int n = static_cast<int>(rs.size());
    sw->notice.clear();

    if (sw->confirm_kill) {
        sw->confirm_kill = false;
        if (k.cp == U'y' && !k.ctrl && sw->selected < n && rs[static_cast<std::size_t>(sw->selected)].session >= 0) {
            const auto& s = m.sessions.list[static_cast<std::size_t>(rs[static_cast<std::size_t>(sw->selected)].session)];
            fx.send(proto::Kill{s.name});
            fx.send(proto::List{});
            sw->notice = "killed " + s.name;
        }
        return fx.tty(render(m));
    }

    if (esc) return close(m, true, fx);
    const bool up = k.special == Special::up || (k.ctrl && (k.cp == U'p' || k.cp == U'k')) || k.special == Special::backtab;
    const bool down = k.special == Special::down || (k.ctrl && (k.cp == U'n' || k.cp == U'j')) || k.special == Special::tab;
    if (up || down) {
        if (n > 0) sw->selected = ((sw->selected + (down ? 1 : -1)) % n + n) % n;
    } else if (k.special == Special::page_up || k.special == Special::home) {
        sw->selected = 0;
    } else if (k.special == Special::page_down || k.special == Special::end) {
        sw->selected = std::max(0, n - 1);
    } else if (k.special == Special::enter) {
        if (n == 0) {
            if (sw->query.empty()) return close(m, true, fx);
            const std::string name = sw->query;
            close(m, false, fx);
            return fx.send(proto::Create{name, "", {}});
        }
        const ui::Row& r = rs[static_cast<std::size_t>(std::clamp(sw->selected, 0, n - 1))];
        if (r.session < 0) {
            const std::string name = sw->query;
            close(m, false, fx);
            return fx.send(proto::Create{name, "", {}});
        }
        const std::string name = m.sessions.list[static_cast<std::size_t>(r.session)].name;
        if (name == m.session) return close(m, true, fx);
        close(m, false, fx);
        return fx.send(proto::Switch{name});
    } else if ((k.ctrl && k.cp == U'x') || k.special == Special::del) {
        if (n > 0 && rs[static_cast<std::size_t>(std::clamp(sw->selected, 0, n - 1))].session >= 0) sw->confirm_kill = true;
    } else if (k.ctrl && k.cp == U'r') {
        if (n > 0 && rs[static_cast<std::size_t>(std::clamp(sw->selected, 0, n - 1))].session >= 0) {
            const auto& s = m.sessions.list[static_cast<std::size_t>(rs[static_cast<std::size_t>(sw->selected)].session)];
            if (s.name == m.session) {
                m.overlay = Prompt{Prompt::Kind::rename, s.name};
            } else {
                sw->notice = "switch to a session to rename it";
            }
        }
    } else {
        const std::string before = sw->query;
        edit_line(sw->query, k);
        if (sw->query != before) sw->selected = 0;
    }
    fx.tty(render(m));
}

// ── live input: find the prefix, forward everything else ──────────────────

void live_input(Model& m, std::string_view in, Fx& fx) {
    std::string out;
    std::size_t i = 0;
    while (i < in.size()) {
        if (m.armed) {
            // The key right after the prefix is a command.
            std::string rest;
            const auto ks = keys::decode(in.substr(i), rest, true);
            if (ks.empty()) break;
            m.armed = false;
            const Key k = ks.front();
            std::size_t used = in.size() - i - rest.size();
            // only consume the first key's bytes: re-decode to find its length
            for (std::size_t len = 1; len <= in.size() - i; ++len) {
                std::string r2;
                if (keys::decode(in.substr(i, len), r2, true).size() == 1 && r2.empty()) { used = len; break; }
            }
            i += used;
            if (k.ctrl && k.cp == static_cast<char32_t>(m.prefix)) {
                out += keys::prefix_bytes(m.prefix);  // prefix twice: send it through
                continue;
            }
            if (k.special == Special::escape) continue;  // changed my mind
            if (auto a = keys::lookup(k.cp)) {
                if (!out.empty()) fx.send(proto::Input{std::exchange(out, {})});
                run_action(m, *a, fx);
                if (!std::holds_alternative<Live>(m.overlay)) {
                    // Anything typed after the command belongs to the overlay.
                    std::string rest2;
                    for (const Key& k2 : keys::decode(in.substr(i), rest2, false)) overlay_key(m, k2, fx);
                    return;
                }
            }
            continue;
        }
        // bracketed paste: never look for the prefix inside a paste
        if (in.substr(i).starts_with("\x1b[200~")) m.in_paste = true;
        if (in.substr(i).starts_with("\x1b[201~")) m.in_paste = false;
        if (!m.in_paste) {
            if (const std::size_t n = keys::match_prefix(in.substr(i), m.prefix)) {
                i += n;
                m.armed = true;
                continue;
            }
        }
        out.push_back(in[i++]);
    }
    if (!out.empty()) fx.send(proto::Input{std::move(out)});
}

}  // namespace

// ── update ────────────────────────────────────────────────────────────────

Cmd Client::update(Model& m, Stdin s) {
    m.now_ms = s.now_ms;
    Fx fx;
    if (std::holds_alternative<Live>(m.overlay)) {
        live_input(m, s.bytes, fx);
    } else if (std::holds_alternative<Waiting>(m.overlay)) {
        // the list is on its way; Esc cancels
        if (s.bytes == "\x1b") m.overlay = Live{};
    } else {
        const std::string all = std::exchange(m.key_rest, {}) + s.bytes;
        for (const Key& k : keys::decode(all, m.key_rest, false)) {
            overlay_key(m, k, fx);
            if (std::holds_alternative<Live>(m.overlay)) break;
        }
        if (!m.key_rest.empty()) {
            using namespace std::chrono_literals;
            fx.cmds.push_back(Cmd::after("esc", 25ms, EscTimeout{}));
        }
    }
    return fx.done();
}

Cmd Client::update(Model& m, EscTimeout) {
    Fx fx;
    if (m.key_rest.empty() || std::holds_alternative<Live>(m.overlay)) return Cmd::none();
    for (const Key& k : keys::decode(std::exchange(m.key_rest, {}), m.key_rest, true)) overlay_key(m, k, fx);
    return fx.done();
}

Cmd Client::update(Model& m, FromServer f) {
    m.now_ms = f.now_ms;
    Fx fx;
    std::visit(
        [&]<class T>(T& msg) {
            if constexpr (std::is_same_v<T, proto::Output>) {
                if (std::holds_alternative<Live>(m.overlay) || std::holds_alternative<Waiting>(m.overlay)) {
                    fx.tty(std::move(msg.bytes));
                } else if (!m.held_overflow) {
                    m.held += msg.bytes;
                    if (m.held.size() > kMaxHeld) {
                        m.held.clear();
                        m.held_overflow = true;  // too much to replay: the Redraw on close repaints
                    }
                }
            } else if constexpr (std::is_same_v<T, proto::Attached>) {
                m.session = msg.name;
            } else if constexpr (std::is_same_v<T, proto::Sessions>) {
                m.sessions = std::move(msg);
                if (auto* w = std::get_if<Waiting>(&m.overlay)) {
                    const auto next = w->next;
                    m.overlay = Live{};
                    using N = Waiting::Next;
                    switch (next) {
                        case N::switcher: open(m, Switcher{}, fx); break;
                        case N::help: open(m, Help{}, fx); break;
                        case N::rename: open(m, Prompt{Prompt::Kind::rename, m.session}, fx); break;
                        case N::kill: open(m, Prompt{Prompt::Kind::kill, ""}, fx); break;
                    }
                } else if (std::holds_alternative<Switcher>(m.overlay)) {
                    auto& sw = std::get<Switcher>(m.overlay);
                    sw.selected = std::min(sw.selected, std::max(0, static_cast<int>(m.sessions.list.size()) - 1));
                    if (m.sessions.list.empty()) return close(m, true, fx);
                    fx.tty(render(m));
                }
            } else if constexpr (std::is_same_v<T, proto::Notice>) {
                if (auto* sw = std::get_if<Switcher>(&m.overlay)) {
                    sw->notice = msg.text;
                    fx.tty(render(m));
                } else if (msg.level == proto::Level::error && msg.session.empty()) {
                    fx.tty(osc_notify(m, "zero", msg.text));
                } else {
                    fx.tty(osc_notify(m, msg.session.empty() ? "zero" : "zero · " + msg.session, msg.text));
                }
            } else if constexpr (std::is_same_v<T, proto::Bye>) {
                if (!std::holds_alternative<Live>(m.overlay)) close(m, false, fx);
                fx.cmds.emplace_back(Farewell{msg.reason, true});
                fx.cmds.push_back(Cmd::quit(0));
            }
        },
        f.msg);
    return fx.done();
}

Cmd Client::update(Model& m, Winch w) {
    if (w.size == m.size || w.size.cols == 0) return Cmd::none();
    m.size = w.size;
    Fx fx;
    fx.send(proto::Resize{w.size});
    if (!std::holds_alternative<Live>(m.overlay) && !std::holds_alternative<Waiting>(m.overlay)) fx.tty(render(m));
    return fx.done();
}

Cmd Client::update(Model& m, ServerLost l) {
    Fx fx;
    if (!std::holds_alternative<Live>(m.overlay)) close(m, false, fx);
    fx.cmds.emplace_back(Farewell{"lost the server: " + l.why, true});
    fx.cmds.push_back(Cmd::quit(1));
    return fx.done();
}

}  // namespace zero::client
