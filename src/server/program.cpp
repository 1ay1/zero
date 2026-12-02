// The server's pure logic: windows and their tabs, clients, and the choice
// between passthrough (native scrollback) and repaint. No fd in sight.
//
// A window is what a terminal shows; it holds tabs, each a shell. A terminal
// that runs `zero` gets a window of its own (the most recent window nobody is
// looking at, or a new one); detaching leaves the window and all its tabs
// running. Two terminals can show the same window (`zero <name>` on both):
// they follow each other's tab, like a mirrored screen.

#include <algorithm>
#include <optional>
#include <cstdlib>
#include <cstring>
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
        cmds.emplace_back(ToClient{c.id, c.tab, std::move(f)});
    }
    void output(const Client& c, std::string bytes) {
        if (!bytes.empty()) send(c, proto::Output{std::move(bytes)});
    }
    void notice(const Client& c, proto::Level lv, std::string where, std::string text) {
        send(c, proto::Notice{lv, std::move(where), std::move(text)});
    }
    Cmd done() {
        if (cmds.empty()) return Cmd::none();
        if (cmds.size() == 1) return std::move(cmds.front());
        return Cmd::batch(std::move(cmds));
    }
};

// ── lookups ───────────────────────────────────────────────────────────────

Tab* find_tab(Model& m, TabId id) {
    auto it = m.tabs.find(id);
    return it == m.tabs.end() ? nullptr : &it->second;
}

Window* find_window(Model& m, WindowId id) {
    auto it = m.windows.find(id);
    return it == m.windows.end() ? nullptr : &it->second;
}

Window* find_window(Model& m, std::string_view name) {
    for (auto& [_, w] : m.windows)
        if (w.name == name) return &w;
    return nullptr;
}

std::uint32_t clients_of(const Model& m, WindowId wid) {
    std::uint32_t n = 0;
    for (const auto& [_, c] : m.clients) n += c.attach_mode && c.window == wid;
    return n;
}

std::uint32_t viewers_of(const Model& m, TabId tid) {
    std::uint32_t n = 0;
    for (const auto& [_, c] : m.clients) n += c.attach_mode && c.tab == tid;
    return n;
}

/// The window a bare `zero` should bring back: the most recent one no
/// terminal is showing (a second terminal gets its own window, like a
/// browser's "new window", instead of mirroring the first).
Window* most_recent_free(Model& m) {
    Window* best = nullptr;
    for (auto& [id, w] : m.windows)
        if (clients_of(m, id) == 0 && (!best || w.used > best->used)) best = &w;
    return best;
}

template <class F>
void each_viewer(Model& m, TabId tid, F&& f) {
    for (auto& [_, c] : m.clients)
        if (c.attach_mode && c.tab == tid) f(c);
}

template <class F>
void each_client_of(Model& m, WindowId wid, F&& f) {
    for (auto& [_, c] : m.clients)
        if (c.attach_mode && c.window == wid) f(c);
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

std::string unique_window_name(Model& m, std::string want, std::string_view cwd) {
    if (want.empty()) want = base_name(cwd);
    if (want.empty()) want = "main";
    if (!find_window(m, want)) return want;
    for (int i = 2;; ++i) {
        std::string n = want + "-" + std::to_string(i);
        if (!find_window(m, n)) return n;
    }
}

std::string tab_cwd(const Tab& t) {
    std::string cwd = t.term->working_dir.empty() ? t.cwd : t.term->working_dir;
    if (cwd.starts_with("file://")) {  // OSC 7 gives a URI: file://host/path
        const auto slash = cwd.find('/', 7);
        cwd = slash == cwd.npos ? std::string{} : cwd.substr(slash);
    }
    return cwd;
}

bool is_shell(std::string_view p) {
    static constexpr std::string_view shells[] = {"bash", "zsh", "fish", "sh", "dash", "nu", "elvish", "xonsh", "ksh", "tcsh"};
    return p.empty() || std::ranges::find(shells, p) != std::end(shells);
}

/// What a tab is called: its name if you gave it one, else what runs in it,
/// else where it is -- like a terminal emulator's tab title.
std::string label_of(const Tab& t) {
    if (!t.name.empty()) return t.name;
    if (!is_shell(t.program)) return t.program;
    std::string b = base_name(tab_cwd(t));
    if (const char* home = std::getenv("HOME"); home && tab_cwd(t) == home) b = "~";
    return b.empty() ? std::string("shell") : b;
}

std::string where(const Model& m, const Tab& t) {
    const auto it = m.windows.find(t.window);
    const std::string w = it == m.windows.end() ? std::string{} : it->second.name;
    return w.empty() ? label_of(t) : w + " · " + label_of(t);
}

std::string title_prefix(const Model& m, const Tab& t) {
    const auto it = m.windows.find(t.window);
    return it == m.windows.end() ? std::string{} : "[" + it->second.name + "] ";
}

// ── tabs and the terminals showing them ───────────────────────────────────

/// The tab takes `size`. Viewers of that size keep passthrough (their
/// terminal reflowed natively, just like the program's view did); the rest
/// become mirrors until they're the active one again.
void resize_tab(Model& m, Tab& t, proto::Size size, Fx& fx) {
    if (size.cols < 2 || size.rows < 2 || t.size == size) return;
    toe::term::resize(*t.term, toe::Extent{size.cols, size.rows});
    t.size = size;
    fx.cmds.emplace_back(SizePty{t.id, size});
    each_viewer(m, t.id, [&](Client& c) {
        if (c.size != size) {
            c.synced = false;
            c.dirty = true;
        }
    });
}

/// Bring a client's terminal in line with a tab: history into native
/// scrollback, then the screen, the modes and the cursor.
void resync(const Model& m, Client& c, Tab& t, bool clear, Fx& fx) {
    const std::string tp = title_prefix(m, t);
    c.filter->reset();
    c.filter->set_title_prefix(tp);
    fx.output(c, term::render_full(*t.term, {.clear_scrollback = clear, .history = c.history, .title_prefix = tp}));
    c.synced = true;
    c.dirty = false;
    c.primary_valid = !t.term->screen.on_alt_screen();
}

/// Show `t` in terminal `c`.
void show(Model& m, Client& c, Tab& t, bool clear, Fx& fx) {
    c.window = t.window;
    c.tab = t.id;
    t.used = ++m.clock;
    t.bell = false;
    t.done = 0;
    resize_tab(m, t, c.size, fx);  // the terminal that looks is the one in charge
    const Window* w = find_window(m, t.window);
    fx.send(c, proto::Attached{t.window.v, w ? w->name : std::string{}, t.id.v});
    resync(m, c, t, clear, fx);
}

/// Window `w` now shows tab `t`: every terminal showing the window follows.
void select_tab(Model& m, Window& w, Tab& t, Fx& fx) {
    if (w.active != t.id) {
        w.previous = w.active;
        w.active = t.id;
    }
    w.used = ++m.clock;
    each_client_of(m, w.id, [&](Client& c) {
        if (c.tab != t.id) show(m, c, t, true, fx);
    });
    m.dirty = m.layout_dirty = true;
}

Tab& create_tab(Model& m, Window& w, proto::Size size, std::string cwd, std::vector<std::string> command,
                const Client& who, std::int64_t now, Fx& fx) {
    const TabId id{m.next_tab++};
    if (size.cols < 2 || size.rows < 2) size = {80, 24};
    toe::term::Config cfg;
    cfg.scrollback_lines = kScrollback;
    // The tab's size is the attached terminal's; a program can't resize the
    // user's window from inside a multiplexer.
    cfg.allow_resize_requests = false;
    Tab t;
    t.id = id;
    t.window = w.id;
    t.term = std::make_shared<toe::term::Model>(cfg, toe::Extent{size.cols, size.rows});
    t.term->title.clear();  // toe's default title is "toe"; ours is the program's, or nothing
    t.cwd = cwd;
    t.size = size;
    t.created_ms = t.active_ms = now;
    t.used = ++m.clock;

    sys::SpawnSpec spec;
    t.command = command;
    t.term_name = who.term;
    t.colorterm = who.colorterm;
    spec.argv = std::move(command);
    spec.cwd = std::move(cwd);
    spec.size = size;
    spec.env.push_back("ZERO_WINDOW=" + w.name);
    // Bytes reach the user's real terminal untouched, so programs must target
    // THAT terminal: its TERM, not an emulator's lowest common denominator.
    spec.env.push_back("TERM=" + (who.term.empty() ? std::string("xterm-256color") : who.term));
    if (!who.colorterm.empty()) spec.env.push_back("COLORTERM=" + who.colorterm);
    fx.cmds.emplace_back(Spawn{id, std::move(spec)});
    // a new tab opens right after the one you're on (as browsers do)
    auto at = std::ranges::find(w.tabs, w.active);
    w.tabs.insert(at == w.tabs.end() ? w.tabs.end() : at + 1, id);
    if (!w.active) w.active = id;
    m.dirty = m.layout_dirty = true;
    return m.tabs.emplace(id, std::move(t)).first->second;
}

Window& create_window(Model& m, std::string name, std::string_view cwd, std::int64_t now) {
    const WindowId id{m.next_window++};
    Window w;
    w.id = id;
    w.name = unique_window_name(m, std::move(name), cwd);
    w.created_ms = now;
    w.used = ++m.clock;
    m.dirty = m.layout_dirty = true;
    return m.windows.emplace(id, std::move(w)).first->second;
}

proto::Windows listing(const Model& m, bool previews) {
    proto::Windows out;
    for (const auto& [wid, w] : m.windows) {
        proto::WindowInfo wi;
        wi.id = wid.v;
        wi.name = w.name;
        wi.clients = clients_of(m, wid);
        wi.created_ms = w.created_ms;
        wi.active = w.active.v;
        for (const TabId tid : w.tabs) {
            const auto it = m.tabs.find(tid);
            if (it == m.tabs.end()) continue;
            const Tab& t = it->second;
            proto::TabInfo i;
            i.id = tid.v;
            i.name = t.name;
            i.label = label_of(t);
            i.title = t.term->title;
            i.cwd = tab_cwd(t);
            i.size = t.size;
            i.created_ms = t.created_ms;
            i.active_ms = t.active_ms;
            i.bell = t.bell;
            i.done = t.done;
            i.nested = t.nested;
            i.alt_screen = t.term->screen.on_alt_screen();
            i.running = t.term->commands.in_progress() != nullptr;
            i.program = t.program;
            if (previews) i.screen = term::screen_shot(*t.term, 60, 220);
            wi.active_ms = std::max(wi.active_ms, t.active_ms);
            wi.tabs.push_back(std::move(i));
        }
        out.list.push_back(std::move(wi));
    }
    return out;
}

/// A tab is gone (its shell exited, or it was closed). Its window shows a
/// neighbour; a window with no tabs left closes, and its terminals are told.
void end_tab(Model& m, TabId tid, std::string_view why, Fx& fx) {
    auto it = m.tabs.find(tid);
    if (it == m.tabs.end()) return;
    const WindowId wid = it->second.window;
    const std::string label = where(m, it->second);
    m.tabs.erase(it);
    m.dirty = m.layout_dirty = true;
    if (Window* w = find_window(m, wid)) {
        auto pos = std::ranges::find(w->tabs, tid);
        const std::size_t idx = static_cast<std::size_t>(pos - w->tabs.begin());
        if (pos != w->tabs.end()) w->tabs.erase(pos);
        if (w->previous == tid) w->previous = {};
        if (w->tabs.empty()) {
            const std::string name = w->name;
            each_client_of(m, wid, [&](Client& c) {
                fx.send(c, proto::Bye{"window " + name + " closed", true});
                fx.cmds.emplace_back(DropClient{c.id});
                c.attach_mode = false;  // gone from the server's point of view
                c.window = {};
                c.tab = {};
            });
            m.windows.erase(wid);
        } else if (w->active == tid) {
            // the last-used tab if there is one, else the one that slid into place
            TabId next = w->previous && find_tab(m, w->previous) ? w->previous : w->tabs[std::min(idx, w->tabs.size() - 1)];
            w->active = {};
            if (Tab* t = find_tab(m, next)) select_tab(m, *w, *t, fx);
            (void)why;
        }
    }
    if (m.tabs.empty() && !m.shutting_down) {
        fx.cmds.emplace_back(Persist{Server::save(m, 0)});  // nothing left: nothing to bring back
        fx.cmds.push_back(Cmd::quit(0));                      // and nothing to keep alive
    }
    (void)label;
}

/// The client typed or attached with a size: it's now the one in charge.
void make_active(Model& m, Client& c, Tab& t, Fx& fx) {
    if (c.synced && c.size == t.size) return;
    resize_tab(m, t, c.size, fx);
    resync(m, c, t, true, fx);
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

    Tab* current() { return c.tab ? find_tab(m, c.tab) : nullptr; }
    Window* window() { return c.window ? find_window(m, c.window) : nullptr; }

    void open_window(Window& w) {
        Tab* t = find_tab(m, w.active);
        if (!t && !w.tabs.empty()) t = find_tab(m, w.tabs.front());
        if (!t) return;
        w.active = t->id;
        w.used = ++m.clock;
        show(m, c, *t, true, fx);
    }

    void operator()(const proto::Hello& h) {
        c.hello = true;
        c.size = h.size;
        c.term = h.term;
        c.colorterm = h.colorterm;
        c.history = h.history;
        if (h.mode != proto::HelloMode::attach) return;
        c.attach_mode = true;
        Window* w = h.window.empty() ? most_recent_free(m) : find_window(m, h.window);
        if (!w) {
            if (!h.window.empty() && !h.create) {
                fx.send(c, proto::Bye{"no window named '" + h.window + "'", false});
                fx.cmds.emplace_back(DropClient{c.id});
                return;
            }
            w = &create_window(m, h.window, h.cwd, now);
            create_tab(m, *w, h.size, h.cwd, h.command, c, now, fx);
        }
        open_window(*w);
    }

    void operator()(const proto::Input& in) {
        Tab* t = current();
        if (!t || in.bytes.empty()) return;
        make_active(m, c, *t, fx);
        fx.cmds.emplace_back(ToPty{t->id, in.bytes});
    }

    void operator()(const proto::Resize& r) {
        const bool was_active = c.synced;
        c.size = r.size;
        Tab* t = current();
        if (!t) return;
        if (was_active) {
            resize_tab(m, *t, r.size, fx);
        } else if (r.size == t->size) {
            resync(m, c, *t, true, fx);
        } else {
            c.dirty = true;
        }
    }

    void operator()(const proto::SelectTab& st) {
        Window* w = window();
        Tab* t = find_tab(m, TabId{st.tab});
        if (!w || !t || t->window != w->id) return;
        select_tab(m, *w, *t, fx);
    }

    void operator()(const proto::NewTab& nt) {
        Window* w = window();
        if (!w) return;
        std::string cwd = nt.cwd;
        if (cwd.empty())
            if (Tab* cur = current()) cwd = tab_cwd(*cur);
        Tab& t = create_tab(m, *w, c.size, cwd, nt.command, c, now, fx);
        select_tab(m, *w, t, fx);
    }

    void operator()(const proto::NewWindow& nw) {
        if (!nw.name.empty() && find_window(m, nw.name))
            return fx.notice(c, proto::Level::error, nw.name, "a window named '" + nw.name + "' exists");
        std::string cwd = nw.cwd;
        if (cwd.empty())
            if (Tab* cur = current()) cwd = tab_cwd(*cur);
        Window& w = create_window(m, nw.name, cwd, now);
        create_tab(m, w, c.attach_mode ? c.size : proto::Size{80, 24}, cwd, nw.command, c, now, fx);
        if (c.attach_mode) open_window(w);
        else fx.notice(c, proto::Level::success, w.name, "opened window " + w.name);
    }

    void operator()(const proto::Open& o) {
        Window* w = find_window(m, o.window);
        if (!w) return fx.notice(c, proto::Level::error, o.window, "no window named '" + o.window + "'");
        if (w->id == c.window) return;
        open_window(*w);
    }

    void operator()(const proto::Rename& rn) {
        if (rn.tab) {
            Tab* t = find_tab(m, TabId{rn.tab});
            if (!t) return fx.notice(c, proto::Level::error, "", "no such tab");
            t->name = rn.to;  // empty: back to the automatic label
            return;
        }
        Window* w = rn.window.empty() ? window() : find_window(m, rn.window);
        if (!w) return fx.notice(c, proto::Level::error, rn.window, "no window named '" + rn.window + "'");
        if (rn.to.empty() || (find_window(m, rn.to) && find_window(m, rn.to) != w))
            return fx.notice(c, proto::Level::error, rn.to, "name '" + rn.to + "' is taken or empty");
        w->name = rn.to;
        each_client_of(m, w->id, [&](Client& o) {
            if (Tab* t = find_tab(m, o.tab)) {
                o.filter->set_title_prefix(title_prefix(m, *t));
                fx.output(o, "\x1b]2;" + title_prefix(m, *t) + t->term->title + "\x1b\\");
            }
            fx.send(o, proto::Attached{w->id.v, w->name, o.tab.v});
        });
        if (!c.attach_mode) fx.notice(c, proto::Level::success, w->name, "renamed to " + w->name);
    }

    void operator()(const proto::Close& cl) {
        if (cl.tab) {
            if (!find_tab(m, TabId{cl.tab})) return fx.notice(c, proto::Level::error, "", "no such tab");
            fx.cmds.emplace_back(Hangup{TabId{cl.tab}});
            end_tab(m, TabId{cl.tab}, "was closed", fx);
            return;
        }
        Window* w = cl.window.empty() ? window() : find_window(m, cl.window);
        if (!w) return fx.notice(c, proto::Level::error, cl.window, "no window named '" + cl.window + "'");
        const std::vector<TabId> tabs = w->tabs;
        for (const TabId t : tabs) {
            fx.cmds.emplace_back(Hangup{t});
            end_tab(m, t, "was closed", fx);
        }
    }

    void operator()(const proto::Cycle& cy) {
        Window* w = window();
        if (!w || w->tabs.empty()) return;
        TabId target{};
        if (cy.dir == 0) {
            target = w->previous;
        } else {
            auto it = std::ranges::find(w->tabs, w->active);
            std::size_t i = it == w->tabs.end() ? 0 : static_cast<std::size_t>(it - w->tabs.begin());
            const std::size_t n = w->tabs.size();
            i = cy.dir > 0 ? (i + 1) % n : (i + n - 1) % n;
            target = w->tabs[i];
        }
        if (Tab* t = find_tab(m, target); t && t->id != c.tab) select_tab(m, *w, *t, fx);
    }

    void operator()(const proto::Detach&) {
        const Window* w = window();
        fx.send(c, proto::Bye{w ? "detached; window " + w->name + " keeps running" : "detached", false});
        fx.cmds.emplace_back(DropClient{c.id});
        // The window is nobody's now (its terminal is leaving): a bare `zero`
        // may bring it back, and the panel stops calling it "open elsewhere".
        c.attach_mode = false;
        c.window = {};
        c.tab = {};
    }

    void operator()(const proto::List&) { fx.send(c, listing(m, c.watching)); }

    void operator()(const proto::Watch& w) { c.watching = w.on; }

    void operator()(const proto::SetHistory& h) { c.history = h.rows; }

    void operator()(const proto::Scroll& sc) {
        Tab* t = current();
        if (!t) return;
        const auto& tm = *t->term;
        const int rows = std::clamp<int>(sc.rows, 1, 500);
        proto::HistoryView hv;
        hv.offset = sc.offset;
        hv.find = sc.find;
        if (!sc.find.empty() && sc.dir != 0) {
            // jump: the next match, put a third of the way down the view
            int col = 0;
            const std::int64_t at = term::find_row(tm, sc.find, sc.from, sc.dir, sc.from < 0, col);
            if (at >= 0) {
                hv.match = at;
                hv.offset = static_cast<std::int32_t>(term::live_top(tm) - (at - rows / 3));
            } else {
                hv.missed = true;
                hv.match = sc.from;
            }
        }
        hv.shot = term::history_shot(tm, hv.offset, rows, c.size.cols, hv.total);
        if (!sc.find.empty()) {
            const std::int64_t first = term::live_top(tm) - hv.offset;
            hv.marks = term::find_marks(tm, sc.find, first, rows);
            const std::int64_t cur = hv.match >= 0 ? hv.match : sc.from;
            for (auto& mk : hv.marks) mk.current = first + mk.row == cur;
        }
        fx.send(c, std::move(hv));
    }

    void operator()(const proto::MoveTab& mv) {
        Tab* t = find_tab(m, TabId{mv.tab});
        Window* w = t ? find_window(m, t->window) : nullptr;
        if (!w) return;
        auto at = std::ranges::find(w->tabs, t->id);
        if (at == w->tabs.end()) return;
        w->tabs.erase(at);
        const std::size_t to = std::min<std::size_t>(mv.to, w->tabs.size());
        w->tabs.insert(w->tabs.begin() + static_cast<std::ptrdiff_t>(to), t->id);
        m.dirty = m.layout_dirty = true;
    }

    void operator()(const proto::Redraw&) {
        if (Tab* t = current()) fx.output(c, term::render_viewport(*t->term, c.size));
    }

    void operator()(const proto::Shutdown&) {
        m.shutting_down = true;
        for (auto& [id, _] : m.tabs) fx.cmds.emplace_back(Hangup{id});
        for (auto& [_, o] : m.clients) {
            fx.send(o, proto::Bye{"server shut down", true});
            fx.cmds.emplace_back(DropClient{o.id});
        }
        m.tabs.clear();
        m.windows.clear();
        fx.cmds.emplace_back(Persist{Server::save(m, now)});  // `zero kill-server` closes them for good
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
        !std::holds_alternative<proto::List>(f.msg) && !std::holds_alternative<proto::Redraw>(f.msg) &&
        !std::holds_alternative<proto::Watch>(f.msg) && !std::holds_alternative<proto::Scroll>(f.msg) &&
        !std::holds_alternative<proto::SetHistory>(f.msg))
        m.dirty = m.layout_dirty = true;
    return fx.done();
}

Cmd Server::update(Model& m, ClientGone g) {
    m.clients.erase(g.id);
    m.dirty = m.layout_dirty = true;
    return Cmd::none();
}

Cmd Server::update(Model& m, PtyData d) {
    Tab* t = find_tab(m, d.id);
    if (!t) return Cmd::none();
    Fx fx;
    t->active_ms = d.now_ms;
    toe::term::Model& tm = *t->term;
    const std::string title_before = tm.title;

    const bool watched = viewers_of(m, t->id) > 0;
    // a zero inside this tab (over ssh, say) says hello and goodbye
    if (d.bytes.find("\x1b]7777;zero;") != std::string::npos) {
        const auto on_at = d.bytes.rfind("\x1b]7777;zero;on"), off_at = d.bytes.rfind("\x1b]7777;zero;off");
        const bool on = on_at != std::string::npos && (off_at == std::string::npos || on_at > off_at);  // the last word wins
        if (on != t->nested) {
            t->nested = on;
            m.dirty = true;
        }
    }
    for (auto& cmd : toe::term::feed_output(tm, d.bytes, d.now_ms)) {
        if (auto* w = std::get_if<toe::WriteChild>(&cmd)) {
            fx.cmds.emplace_back(ToPty{t->id, std::move(w->bytes)});
        } else if (std::holds_alternative<toe::RingBell>(cmd) && !watched && !t->bell) {
            t->bell = true;
            m.dirty = m.layout_dirty = true;
            for (auto& [_, c] : m.clients)
                if (c.attach_mode) fx.notice(c, proto::Level::warning, where(m, *t), "🔔 bell in " + where(m, *t));
        }
    }
    // Background activity and title changes show on the tab bar; an open
    // panel shows every screen live.
    bool previews = false;
    for (const auto& [_, c] : m.clients) previews = previews || (c.attach_mode && c.watching);
    if (!watched || tm.title != title_before || previews) m.dirty = true;
    m.screen_dirty = true;

    // A command finished while nobody was watching: say so, wherever they are.
    if (const auto* b = tm.commands.last_completed(); b && b->id != t->seen_command) {
        t->seen_command = b->id;
        if (!watched) {  // the tab's ✓ / ✗ on the bar
            t->done = b->succeeded() ? 1 : 2;
            m.dirty = true;
        }
        if (!watched && b->duration_ms() >= 3000) {
            const std::string cmd = first_line(tm.screen.text_between_abs(b->input_row, b->output_row, b->input_col), 48);
            const bool ok = b->succeeded();
            const std::string text = (cmd.empty() ? std::string("command") : "`" + cmd + "`") +
                                     (ok ? " finished" : " failed (exit " + std::to_string(b->exit_code.value_or(-1)) + ")") +
                                     " in " + where(m, *t) + " after " + human_ms(b->duration_ms());
            for (auto& [_, c] : m.clients)
                if (c.attach_mode) fx.notice(c, ok ? proto::Level::success : proto::Level::error, where(m, *t), text);
        }
    }

    const bool alt = tm.screen.on_alt_screen();
    each_viewer(m, t->id, [&](Client& c) {
        if (!c.synced) {
            c.dirty = true;
        } else if (!c.primary_valid && !alt) {
            // Attached while a full-screen program ran, so this terminal never
            // got the primary screen. The program just left: send it now.
            resync(m, c, *t, true, fx);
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
    m.dirty = m.layout_dirty = true;
    end_tab(m, p.id, "exited", fx);
    return fx.done();
}

Cmd Server::update(Model& m, Spawned s) {
    if (Tab* t = find_tab(m, s.id)) t->pid = s.pid;
    return Cmd::none();
}

Cmd Server::update(Model& m, SpawnFailed f) {
    Fx fx;
    each_viewer(m, f.id, [&](Client& c) { fx.notice(c, proto::Level::error, "", "couldn't start shell: " + f.why); });
    end_tab(m, f.id, "failed to start", fx);
    return fx.done();
}

Cmd Server::update(Model& m, Foreground f) {
    if (Tab* t = find_tab(m, f.id)) {
        if (t->program != f.program) m.dirty = m.layout_dirty = true;  // the tab's label may change
        t->program = std::move(f.program);
        if (!f.cwd.empty() && f.cwd != t->cwd) {
            t->cwd = std::move(f.cwd);
            m.dirty = m.layout_dirty = true;
        }
    }
    return Cmd::none();
}

Cmd Server::update(Model& m, Tick) {
    Fx fx;
    for (auto& [_, c] : m.clients) {
        if (!c.dirty) continue;
        c.dirty = false;
        if (Tab* t = find_tab(m, c.tab)) fx.output(c, term::render_viewport(*t->term, c.size));
    }
    return fx.done();
}

Cmd Server::update(Model& m, Push) {
    if (!m.dirty) return Cmd::none();
    m.dirty = false;
    Fx fx;
    std::optional<proto::Windows> plain, live;  // built only if someone needs them
    for (auto& [_, c] : m.clients) {
        if (!c.attach_mode || !c.hello) continue;
        auto& l = c.watching ? live : plain;
        if (!l) l = listing(m, c.watching);
        fx.send(c, *l);
    }
    return fx.done();
}

// ── saving and restoring ──────────────────────────────────────────────────
//
// The server writes its windows, their tabs (name, folder, command, size)
// and each tab's recent output to disk as they change: the layout within a
// second, screens at most every ten. When it starts again -- after a
// reboot, a crash, a `kill -9` -- it rebuilds every window: each tab gets a
// fresh shell in the same folder, under the output it had.

constexpr int kSavedLines = 2000;   // per tab
constexpr std::uint32_t kScreenEvery = 10;  // seconds between screen-only saves

std::string Server::save(const Model& m, std::int64_t now_ms) {
    proto::Saved st;
    st.saved_ms = now_ms;
    for (const auto& [wid, w] : m.windows) {
        proto::SavedWindow sw;
        sw.name = w.name;
        for (std::size_t i = 0; i < w.tabs.size(); ++i) {
            const auto it = m.tabs.find(w.tabs[i]);
            if (it == m.tabs.end()) continue;
            const Tab& t = it->second;
            if (t.id == w.active) sw.active = static_cast<std::uint32_t>(sw.tabs.size());
            if (sw.term.empty()) sw.term = t.term_name, sw.colorterm = t.colorterm;
            proto::SavedTab stab;
            stab.name = t.name;
            // where the shell is now (a shell without OSC 7 never told us
            // about its last `cd`); what we know, if it's gone
            stab.cwd = t.term->working_dir.empty() ? sys::process_cwd(t.pid) : tab_cwd(t);
            if (stab.cwd.empty()) stab.cwd = tab_cwd(t);
            stab.command = t.command;
            stab.size = t.size;
            stab.screen = term::transcript(*t.term, kSavedLines);
            sw.tabs.push_back(std::move(stab));
        }
        if (!sw.tabs.empty()) st.windows.push_back(std::move(sw));
    }
    std::string out(proto::kSavedMagic, sizeof proto::kSavedMagic);
    const auto fp = wire::to_le(proto::kSavedFingerprint);
    out.append(reinterpret_cast<const char*>(&fp), sizeof fp);
    wire::append_frame(out, st);
    return out;
}

std::pair<Server::Model, Server::Cmd> Server::restore(std::string_view bytes, std::int64_t now_ms) {
    Model m;
    if (bytes.size() < 16 || bytes.substr(0, 8) != std::string_view(proto::kSavedMagic, 8)) return {std::move(m), Cmd::none()};
    std::uint64_t fp = 0;
    std::memcpy(&fp, bytes.data() + 8, 8);
    if (wire::to_le(fp) != proto::kSavedFingerprint) return {std::move(m), Cmd::none()};  // another zero's format
    wire::FrameReader<proto::Saved> fr;
    fr.feed(bytes.substr(16));
    auto got = fr.next();
    if (!got || !*got) return {std::move(m), Cmd::none()};
    const proto::Saved& st = **got;

    Fx fx;
    for (const auto& sw : st.windows) {
        if (sw.tabs.empty()) continue;
        Window& w = create_window(m, sw.name, sw.tabs.front().cwd, now_ms);
        Client who;  // the terminal they were started for
        who.term = sw.term;
        who.colorterm = sw.colorterm;
        std::vector<TabId> order;
        for (const auto& stab : sw.tabs) {
            Tab& t = create_tab(m, w, stab.size, stab.cwd, stab.command, who, now_ms, fx);
            t.name = stab.name;
            // its old output, then a quiet line saying what happened; the
            // new shell's prompt comes up under it
            (void)toe::term::feed_output(*t.term, stab.screen);
            (void)toe::term::feed_output(*t.term, "\x1b[2m── zero restarted · a new shell, same folder ──\x1b[0m\r\n");
            order.push_back(t.id);
        }
        w.tabs = order;  // as they were (create_tab inserts after the active tab)
        w.active = order[std::min<std::size_t>(sw.active, order.size() - 1)];
        w.previous = {};
    }
    m.dirty = false;
    m.layout_dirty = false;
    return {std::move(m), fx.done()};
}

Cmd Server::update(Model& m, SaveTick) {
    ++m.save_ticks;
    if (!m.layout_dirty && !(m.screen_dirty && m.save_ticks >= kScreenEvery)) return Cmd::none();
    m.layout_dirty = m.screen_dirty = false;
    m.save_ticks = 0;
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    return Persist{save(m, now)};
}

Server::Sub Server::subscribe(const Model& m) {
    using namespace std::chrono_literals;
    const auto [repaint, push, unsaved] = subs_key(m);
    std::vector<Sub> subs;
    if (unsaved) subs.push_back(Sub::every(1000ms, SaveTick{}));
    if (repaint) subs.push_back(Sub::every(33ms, Tick{}));
    if (push) subs.push_back(Sub::every(200ms, Push{}));
    if (subs.empty()) return Sub::none();
    if (subs.size() == 1) return std::move(subs.front());
    return Sub::batch(std::move(subs));
}

}  // namespace zero::server
