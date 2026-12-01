// The server's pure logic: sessions, clients, attach/switch, and the choice
// between passthrough (native scrollback) and repaint. No fd in sight.

#include <algorithm>
#include <toe/term/update.hpp>

#include "zero/server/server.hpp"

namespace zero::server {

namespace {

using Cmd = Server::Cmd;
using Model = Server::Model;

constexpr int kScrollback = 10000;

/// Effects for one step, in order.
struct Fx {
    std::vector<Cmd> cmds;

    void send(const Client& c, const proto::ServerMsg& msg) {
        std::string f;
        wire::append_frame(f, msg);
        cmds.emplace_back(ToClient{c.id, c.session, std::move(f)});
    }
    void output(const Client& c, std::string bytes) {
        if (!bytes.empty()) send(c, proto::Output{std::move(bytes)});
    }
    void notice(const Client& c, proto::Level lv, std::string session, std::string text) {
        send(c, proto::Notice{lv, std::move(session), std::move(text)});
    }
    Cmd done() {
        if (cmds.empty()) return Cmd::none();
        if (cmds.size() == 1) return std::move(cmds.front());
        return Cmd::batch(std::move(cmds));
    }
};

std::string prefix_of(const Session& s) { return "[" + s.name + "] "; }

Session* find(Model& m, SessionId id) {
    auto it = m.sessions.find(id);
    return it == m.sessions.end() ? nullptr : &it->second;
}

Session* find(Model& m, std::string_view name) {
    for (auto& [_, s] : m.sessions)
        if (s.name == name) return &s;
    return nullptr;
}

Session* most_recent(Model& m, SessionId except = {}) {
    Session* best = nullptr;
    for (auto& [id, s] : m.sessions)
        if (id != except && (!best || s.used > best->used)) best = &s;
    return best;
}

std::string base_name(std::string_view path) {
    while (path.size() > 1 && path.back() == '/') path.remove_suffix(1);
    const auto slash = path.rfind('/');
    std::string b{slash == path.npos ? path : path.substr(slash + 1)};
    for (char& ch : b)
        if (ch == ' ' || ch == '.' || ch == ':') ch = '-';
    while (!b.empty() && b.front() == '-') b.erase(0, 1);
    return b;
}

std::string unique_name(Model& m, std::string want, std::string_view cwd) {
    if (want.empty()) want = base_name(cwd);
    if (want.empty()) want = "main";
    if (!find(m, want)) return want;
    for (int i = 2;; ++i) {
        std::string n = want + "-" + std::to_string(i);
        if (!find(m, n)) return n;
    }
}

template <class F>
void each_client_of(Model& m, SessionId sid, F&& f) {
    for (auto& [_, c] : m.clients)
        if (c.attach_mode && c.session == sid) f(c);
}

std::uint32_t clients_of(const Model& m, SessionId sid) {
    std::uint32_t n = 0;
    for (const auto& [_, c] : m.clients) n += c.attach_mode && c.session == sid;
    return n;
}

/// The session takes `size`. Clients of that size keep passthrough (their
/// terminal reflowed natively, just like the program's view did); the rest
/// become mirrors until they're the active one again.
void resize_session(Model& m, Session& s, proto::Size size, Fx& fx) {
    if (size.cols < 2 || size.rows < 2 || s.size == size) return;
    toe::term::resize(*s.term, toe::Extent{size.cols, size.rows});
    s.size = size;
    fx.cmds.emplace_back(SizePty{s.id, size});
    each_client_of(m, s.id, [&](Client& c) {
        if (c.size != size) {
            c.synced = false;
            c.dirty = true;
        }
    });
}

/// Bring a client's terminal in line with a session: history into native
/// scrollback, then the screen, the modes and the cursor.
void resync(Client& c, Session& s, bool clear, Fx& fx) {
    c.filter->reset();
    c.filter->set_title_prefix(prefix_of(s));
    fx.output(c, term::render_full(*s.term, {.clear_scrollback = clear,
                                             .history = c.history,
                                             .title_prefix = prefix_of(s)}));
    c.synced = true;
    c.dirty = false;
    c.primary_valid = !s.term->screen.on_alt_screen();
}

void attach(Model& m, Client& c, Session& s, bool clear, Fx& fx) {
    if (c.session && c.session != s.id) c.previous = c.session;
    c.session = s.id;
    s.used = ++m.clock;
    s.bell = false;
    resize_session(m, s, c.size, fx);  // the attaching client is the active one
    fx.send(c, proto::Attached{s.id.v, s.name});
    resync(c, s, clear, fx);
}

Session& create_session(Model& m, std::string name, proto::Size size, std::string cwd,
                        std::vector<std::string> command, const Client& who, std::int64_t now, Fx& fx) {
    const SessionId id{m.next_session++};
    if (size.cols < 2 || size.rows < 2) size = {80, 24};
    toe::term::Config cfg;
    cfg.scrollback_lines = kScrollback;
    // The session's size is the attached terminal's; a program can't resize
    // the user's window from inside a multiplexer.
    cfg.allow_resize_requests = false;
    Session s;
    s.id = id;
    s.name = unique_name(m, std::move(name), cwd);
    s.term = std::make_shared<toe::term::Model>(cfg, toe::Extent{size.cols, size.rows});
    s.term->title.clear();  // toe's default title is "toe"; ours is the program's, or nothing
    s.cwd = cwd;
    s.size = size;
    s.created_ms = s.active_ms = now;
    s.used = ++m.clock;

    sys::SpawnSpec spec;
    spec.argv = std::move(command);
    spec.cwd = std::move(cwd);
    spec.size = size;
    spec.env.push_back("ZERO_SESSION=" + s.name);
    // Bytes reach the user's real terminal untouched, so programs must target
    // THAT terminal: its TERM, not an emulator's lowest common denominator.
    spec.env.push_back("TERM=" + (who.term.empty() ? std::string("xterm-256color") : who.term));
    if (!who.colorterm.empty()) spec.env.push_back("COLORTERM=" + who.colorterm);
    fx.cmds.emplace_back(Spawn{id, std::move(spec)});
    return m.sessions.emplace(id, std::move(s)).first->second;
}

proto::Sessions listing(const Model& m) {
    proto::Sessions out;
    for (const auto& [id, s] : m.sessions) {
        proto::SessionInfo i;
        i.id = id.v;
        i.name = s.name;
        i.title = s.term->title;
        i.cwd = s.term->working_dir.empty() ? s.cwd : s.term->working_dir;
        i.size = s.size;
        i.clients = clients_of(m, id);
        i.created_ms = s.created_ms;
        i.active_ms = s.active_ms;
        i.bell = s.bell;
        i.alt_screen = s.term->screen.on_alt_screen();
        i.running = s.term->commands.in_progress() != nullptr;
        i.program = s.program;
        i.preview = term::plain_tail(*s.term, 14, 160);
        out.list.push_back(std::move(i));
    }
    return out;
}

/// A session is gone (its pty closed, or it was killed). Its clients move to
/// the most recent other session, or are told goodbye.
Cmd end_session(Model& m, SessionId sid, std::string_view why, Fx& fx) {
    auto it = m.sessions.find(sid);
    if (it == m.sessions.end()) return fx.done();
    const std::string name = it->second.name;
    m.sessions.erase(it);
    for (auto& [_, c] : m.clients) {
        if (c.previous == sid) c.previous = {};
        if (!c.attach_mode || c.session != sid) continue;
        c.session = {};
        if (Session* next = most_recent(m)) {
            attach(m, c, *next, true, fx);
            fx.notice(c, proto::Level::info, name, "session " + name + " " + std::string(why));
        } else {
            fx.send(c, proto::Bye{"session " + name + " " + std::string(why), true});
            fx.cmds.emplace_back(DropClient{c.id});
        }
    }
    if (m.sessions.empty() && !m.shutting_down) {
        fx.cmds.push_back(Cmd::quit(0));  // last session gone: the server's job is done
    }
    return fx.done();
}

/// The client typed or attached with a size: it's now the one in charge.
void make_active(Model& m, Client& c, Session& s, Fx& fx) {
    if (c.synced && c.size == s.size) return;
    resize_session(m, s, c.size, fx);
    resync(c, s, true, fx);
}

std::string first_line(std::string s, std::size_t max) {
    if (auto nl = s.find('\n'); nl != s.npos) s.resize(nl);
    while (!s.empty() && s.back() == ' ') s.pop_back();
    if (s.size() > max) s = s.substr(0, max - 1) + "…";
    return s;
}

std::string human_ms(std::int64_t ms) {
    if (ms < 60'000) return std::to_string(ms / 1000) + "s";
    if (ms < 3'600'000) return std::to_string(ms / 60'000) + "m" + std::to_string(ms / 1000 % 60) + "s";
    return std::to_string(ms / 3'600'000) + "h" + std::to_string(ms / 60'000 % 60) + "m";
}

// ── client messages ───────────────────────────────────────────────────────

struct OnClient {
    Model& m;
    Client& c;
    Fx& fx;
    std::int64_t now;

    Session* current() { return c.session ? find(m, c.session) : nullptr; }

    void operator()(const proto::Hello& h) {
        c.hello = true;
        c.size = h.size;
        c.term = h.term;
        c.colorterm = h.colorterm;
        c.history = h.history;
        if (h.mode != proto::HelloMode::attach) return;
        c.attach_mode = true;
        Session* s = h.session.empty() ? most_recent(m) : find(m, h.session);
        if (!s) {
            if (!h.create) {
                fx.send(c, proto::Bye{"no session named '" + h.session + "'", false});
                fx.cmds.emplace_back(DropClient{c.id});
                return;
            }
            s = &create_session(m, h.session, h.size, h.cwd, h.command, c, now, fx);
        }
        attach(m, c, *s, false, fx);
    }

    void operator()(const proto::Input& in) {
        Session* s = current();
        if (!s || in.bytes.empty()) return;
        make_active(m, c, *s, fx);
        fx.cmds.emplace_back(ToPty{s->id, in.bytes});
    }

    void operator()(const proto::Resize& r) {
        const bool was_active = c.synced;
        c.size = r.size;
        Session* s = current();
        if (!s) return;
        if (was_active) {
            resize_session(m, *s, r.size, fx);
        } else if (r.size == s->size) {
            resync(c, *s, true, fx);
        } else {
            c.dirty = true;
        }
    }

    void operator()(const proto::Switch& sw) {
        Session* s = find(m, sw.name);
        if (!s) return fx.notice(c, proto::Level::error, sw.name, "no session named '" + sw.name + "'");
        if (s->id == c.session) return;
        attach(m, c, *s, true, fx);
    }

    void operator()(const proto::Create& cr) {
        if (Session* s = cr.name.empty() ? nullptr : find(m, cr.name)) {
            if (!c.attach_mode) return fx.notice(c, proto::Level::error, cr.name, "session '" + cr.name + "' exists");
            if (s->id != c.session) attach(m, c, *s, true, fx);
            return;
        }
        std::string cwd = cr.cwd;
        if (cwd.empty())
            if (Session* cur = current()) cwd = cur->term->working_dir.empty() ? cur->cwd : cur->term->working_dir;
        if (cwd.starts_with("file://")) {  // OSC 7 gives a URI: file://host/path
            const auto slash = cwd.find('/', 7);
            cwd = slash == cwd.npos ? std::string{} : cwd.substr(slash);
        }
        Session& s = create_session(m, cr.name, c.size, cwd, cr.command, c, now, fx);
        if (c.attach_mode) {
            attach(m, c, s, true, fx);
        } else {
            fx.notice(c, proto::Level::success, s.name, "created " + s.name);
        }
    }

    void operator()(const proto::Rename& rn) {
        Session* s = rn.from.empty() ? current() : find(m, rn.from);
        if (!s) return fx.notice(c, proto::Level::error, rn.from, "no such session");
        if (rn.to.empty() || (find(m, rn.to) && find(m, rn.to) != s))
            return fx.notice(c, proto::Level::error, rn.to, "name '" + rn.to + "' is taken or empty");
        s->name = rn.to;
        const SessionId sid = s->id;
        each_client_of(m, sid, [&](Client& o) {
            o.filter->set_title_prefix(prefix_of(*s));
            fx.output(o, "\x1b]2;" + prefix_of(*s) + s->term->title + "\x1b\\");
        });
    }

    void operator()(const proto::Kill& k) {
        Session* s = k.name.empty() ? current() : find(m, k.name);
        if (!s) return fx.notice(c, proto::Level::error, k.name, "no such session");
        const SessionId sid = s->id;
        fx.cmds.emplace_back(Hangup{sid});
        (void)end_session(m, sid, "was killed", fx);
    }

    void operator()(const proto::Cycle& cy) {
        if (m.sessions.empty()) return;
        Session* target = nullptr;
        if (cy.dir == 0) {
            target = c.previous ? find(m, c.previous) : most_recent(m, c.session);
        } else {
            auto it = m.sessions.find(c.session);
            if (it == m.sessions.end()) it = m.sessions.begin();
            if (cy.dir > 0) {
                ++it;
                if (it == m.sessions.end()) it = m.sessions.begin();
            } else {
                if (it == m.sessions.begin()) it = m.sessions.end();
                --it;
            }
            target = &it->second;
        }
        if (target && target->id != c.session) attach(m, c, *target, true, fx);
    }

    void operator()(const proto::Detach&) {
        const Session* s = current();
        fx.send(c, proto::Bye{s ? "detached from " + s->name : "detached", false});
        fx.cmds.emplace_back(DropClient{c.id});
    }

    void operator()(const proto::List&) { fx.send(c, listing(m)); }

    void operator()(const proto::Redraw&) {
        if (Session* s = current()) fx.output(c, term::render_viewport(*s->term, c.size));
    }

    void operator()(const proto::Shutdown&) {
        m.shutting_down = true;
        for (auto& [id, _] : m.sessions) fx.cmds.emplace_back(Hangup{id});
        for (auto& [_, o] : m.clients) {
            fx.send(o, proto::Bye{"server shut down", true});
            fx.cmds.emplace_back(DropClient{o.id});
        }
        m.sessions.clear();
        fx.cmds.push_back(Cmd::quit(0));
    }
};

}  // namespace

// ── update ────────────────────────────────────────────────────────────────

Cmd Server::update(Model& m, Accepted a) {
    Client c;
    c.id = a.id;
    m.clients.emplace(a.id, std::move(c));
    return Cmd::none();
}

Cmd Server::update(Model& m, FromClient f) {
    auto it = m.clients.find(f.id);
    if (it == m.clients.end()) return Cmd::none();
    Fx fx;
    if (!it->second.hello && !std::holds_alternative<proto::Hello>(f.msg)) return Cmd::none();
    std::visit(OnClient{m, it->second, fx, f.now_ms}, f.msg);
    // Anything but typing, resizing and queries can change what the tab bar shows.
    if (!std::holds_alternative<proto::Input>(f.msg) && !std::holds_alternative<proto::Resize>(f.msg) &&
        !std::holds_alternative<proto::List>(f.msg) && !std::holds_alternative<proto::Redraw>(f.msg))
        m.sessions_dirty = true;
    return fx.done();
}

Cmd Server::update(Model& m, ClientGone g) {
    m.clients.erase(g.id);
    m.sessions_dirty = true;
    return Cmd::none();
}

Cmd Server::update(Model& m, PtyData d) {
    Session* s = find(m, d.id);
    if (!s) return Cmd::none();
    Fx fx;
    s->active_ms = d.now_ms;
    toe::term::Model& t = *s->term;
    const std::string title_before = t.title;

    const bool attached = clients_of(m, s->id) > 0;
    for (auto& cmd : toe::term::feed_output(t, d.bytes, d.now_ms)) {
        if (auto* w = std::get_if<toe::WriteChild>(&cmd)) {
            fx.cmds.emplace_back(ToPty{s->id, std::move(w->bytes)});
        } else if (std::holds_alternative<toe::RingBell>(cmd) && !attached && !s->bell) {
            s->bell = true;
            m.sessions_dirty = true;
            for (auto& [_, c] : m.clients)
                if (c.attach_mode) fx.notice(c, proto::Level::warning, s->name, "🔔 bell in " + s->name);
        }
    }
    // Background activity and title changes show on every client's tab bar.
    if (!attached || t.title != title_before) m.sessions_dirty = true;

    // A command finished while nobody was watching: say so, wherever they are.
    if (const auto* b = t.commands.last_completed(); b && b->id != s->seen_command) {
        s->seen_command = b->id;
        if (!attached && b->duration_ms() >= 3000) {
            const std::string cmd = first_line(t.screen.text_between_abs(b->input_row, b->output_row, b->input_col), 48);
            const bool ok = b->succeeded();
            const std::string text = (cmd.empty() ? std::string("command") : "`" + cmd + "`") +
                                     (ok ? " finished" : " failed (exit " + std::to_string(b->exit_code.value_or(-1)) + ")") +
                                     " in " + s->name + " after " + human_ms(b->duration_ms());
            for (auto& [_, c] : m.clients)
                if (c.attach_mode) fx.notice(c, ok ? proto::Level::success : proto::Level::error, s->name, text);
        }
    }

    const bool alt = t.screen.on_alt_screen();
    each_client_of(m, s->id, [&](Client& c) {
        if (!c.synced) {
            c.dirty = true;
        } else if (!c.primary_valid && !alt) {
            // Attached while a full-screen program ran, so this terminal never
            // got the primary screen. The program just left: send it now.
            resync(c, *s, true, fx);
        } else {
            std::string out;
            c.filter->feed(d.bytes, out);
            fx.output(c, std::move(out));
        }
    });
    return fx.done();
}

Cmd Server::update(Model& m, PtyClosed p) {
    Fx fx;
    m.sessions_dirty = true;
    return end_session(m, p.id, "exited", fx);
}

Cmd Server::update(Model& m, Spawned s) {
    if (Session* ss = find(m, s.id)) ss->pid = s.pid;
    return Cmd::none();
}

Cmd Server::update(Model& m, SpawnFailed f) {
    Fx fx;
    each_client_of(m, f.id, [&](Client& c) { fx.notice(c, proto::Level::error, "", "couldn't start shell: " + f.why); });
    return end_session(m, f.id, "failed to start", fx);
}

Cmd Server::update(Model& m, Foreground f) {
    if (Session* s = find(m, f.id)) {
        if (s->program != f.program) m.sessions_dirty = true;
        s->program = std::move(f.program);
        if (!f.cwd.empty()) s->cwd = std::move(f.cwd);
    }
    return Cmd::none();
}

Cmd Server::update(Model& m, Tick) {
    Fx fx;
    for (auto& [_, c] : m.clients) {
        if (!c.dirty) continue;
        c.dirty = false;
        if (Session* s = find(m, c.session)) fx.output(c, term::render_viewport(*s->term, c.size));
    }
    return fx.done();
}

Cmd Server::update(Model& m, Push) {
    if (!m.sessions_dirty) return Cmd::none();
    m.sessions_dirty = false;
    Fx fx;
    const proto::Sessions list = listing(m);
    for (auto& [_, c] : m.clients)
        if (c.attach_mode && c.hello) fx.send(c, list);
    return fx.done();
}

Server::Sub Server::subscribe(const Model& m) {
    using namespace std::chrono_literals;
    const auto [repaint, push] = subs_key(m);
    std::vector<Sub> subs;
    if (repaint) subs.push_back(Sub::every(33ms, Tick{}));
    if (push) subs.push_back(Sub::every(200ms, Push{}));
    if (subs.empty()) return Sub::none();
    if (subs.size() == 1) return std::move(subs.front());
    return Sub::batch(std::move(subs));
}

}  // namespace zero::server
