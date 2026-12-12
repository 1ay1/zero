// `zero ssh host [window]`: your windows on another machine, resumable.
//
// zero streams a program's bytes to your terminal untouched, so running it
// over ssh is already native: scrollback, mouse, colours all just work.
// What ssh does badly is staying connected. So this command:
//   - finds zero on the host, or copies this binary over (~/.local/bin/zero);
//   - opens your window there with a RESUME TOKEN, which the remote zero
//     keeps pointing at whatever window you're looking at as you switch;
//   - stays in charge: when the connection drops (wifi changes, the laptop
//     sleeps, a network hiccup), it puts your terminal back in order, shows
//     a status line where the tab bar was, retries on its own, and when the
//     host answers again reopens the very window you were in, under its
//     last screen of output. The window kept running the whole time.

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <optional>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <maya/host/run.hpp>  // the screens of zero ssh: maya programs, on maya's terminal host
#include <maya/maya.hpp>
#include <maya/runtime.hpp>

#include "zero/client/hosts.hpp"
#include "zero/oneshot.hpp"
#include "zero/sys/sys.hpp"
#include <toe/term/paint.hpp>  // append_utf8
#include "zero/term/snapshot.hpp"

namespace zero::remote {

namespace {

namespace mp = maya::platform;

std::string quote(const std::string& s) {
    std::string q = "'";
    for (char c : s) q += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return q + "'";
}

/// Could this binary run on a machine whose `uname -sm` is `machine`?
/// Unknown (an odd shell, a stand-in ssh) says yes: trying costs one copy.
bool same_platform(const std::string& machine) {
    const auto sp = machine.find(' ');
    if (sp == std::string::npos) return true;
    const std::string os = machine.substr(0, sp);
    std::string arch = machine.substr(sp + 1);
    while (!arch.empty() && (arch.back() == '\r' || arch.back() == ' ')) arch.pop_back();
    if (arch == "arm64") arch = "aarch64";
    if (arch == "amd64") arch = "x86_64";
    // (a Windows zero is never what a POSIX machine runs: the release is)
    const char* my_os = MAYA_OS_APPLE ? "Darwin" : MAYA_OS_WINDOWS ? "Windows" : "Linux";
    const char* my_arch = MAYA_CPU_ARM64 ? "aarch64" : MAYA_CPU_X86_64 ? "x86_64" : "";
    return os == my_os && (!*my_arch || arch == my_arch);
}

/// The ssh to run: $ZERO_SSH (tests use a stand-in), else ssh (OpenSSH,
/// which Windows 10+ ships too).
std::string ssh_bin() {
    const char* e = std::getenv("ZERO_SSH");
    if (e && *e) return e;
    const std::string found = mp::find_program("ssh");
    return found.empty() ? std::string("ssh") : found;
}

/// A child's exit status as a shell would say it (255: ssh couldn't connect,
/// or the child couldn't run at all).
int status_of(const mp::exit_status& st) {
    return st.how == mp::exit_status::kind::exited ? (st.code & 0xff) : 255;
}

/// Run ssh with args (maya's process), waiting for it: this is one-shot
/// work before any loop. stdin is `input` (empty: the null device), stdout
/// into `out` if given, stderr dropped if `quiet`. Returns its exit status.
int run_ssh(const std::vector<std::string>& args, std::string* out, bool quiet = false, const std::string& input = {}) {
    mp::process_spec spec;
    spec.argv = {ssh_bin()};
    spec.argv.insert(spec.argv.end(), args.begin(), args.end());
    spec.stdin_from = input.empty() ? mp::stream_to::null : mp::stream_to::pipe;
    spec.stdout_to = out ? mp::stream_to::pipe : mp::stream_to::inherit;
    spec.stderr_to = quiet ? mp::stream_to::null : mp::stream_to::inherit;
    spec.new_session = false;  // (ssh may ask for a password on this terminal)
    auto p = mp::native_process::spawn(spec);
    if (!p) return 255;
    // Feed and drain at once: a pipe is a small buffer, and a remote that
    // writes while we write would otherwise wait on us forever.
    std::size_t fed = 0;
    const auto in = p->stdin_handle();
    const auto o = p->stdout_handle();
    bool out_open = out && o, in_open = !input.empty() && in;
    char buf[65536];
    for (;;) {
        bool moved = false;
        if (in_open) {
            auto n = mp::write_some_to(*in, input.data() + fed, input.size() - fed);
            if (n && *n > 0) { fed += *n; moved = true; }
            else if (!n && n.error().code != std::errc::operation_would_block) in_open = false;
            if (fed == input.size()) in_open = false;
            if (!in_open) p->close_stdin();
        }
        if (out_open) {
            auto n = mp::read_some_from(*o, buf, sizeof buf);
            if (n && *n > 0) { out->append(buf, *n); moved = true; }
            else if (!n && n.error().code != std::errc::operation_would_block) out_open = false;
            else if (n && *n == 0) out_open = false;
        }
        if (!in_open && !out_open) {
            if (auto st = p->reap()) return status_of(*st);
        }
        if (!moved) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

/// Run the interactive session: ssh owns this terminal (its stdio is ours)
/// until it ends. Our Ctrl+C is ssh's to send on: we just wait.
int run_session(const std::vector<std::string>& args) {
    mp::process_spec spec;
    spec.argv = {ssh_bin()};
    spec.argv.insert(spec.argv.end(), args.begin(), args.end());
    spec.stdin_from = spec.stdout_to = spec.stderr_to = mp::stream_to::inherit;
    spec.new_session = false;
    auto p = mp::native_process::spawn(spec);
    if (!p) return 255;
    const maya::TtySnapshot::KeysToChild held;  // ^C and ^\ are the session's, not ours
    for (;;) {
        if (auto st = p->reap()) return status_of(*st);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

std::string new_token() {
    std::random_device rd;
    std::string t;
    for (int i = 0; i < 4; ++i) {
        char buf[9];
        std::snprintf(buf, sizeof buf, "%08x", static_cast<unsigned>(rd()));
        t += buf;
    }
    return t;
}

void out(std::string_view s) { mp::std_write(1, s); }

/// Whatever the remote zero left set on this terminal (it couldn't clean up:
/// the connection was gone), undone: region, modes, mouse, keyboard flags.
void reset_terminal() {
    out("\x1b[?2026l\x1b" "7\x1b[r\x1b" "8\x1b[0m\x1b[?1049l\x1b[?25h\x1b[0 q\x1b[?2004l\x1b[?1l\x1b>"
        "\x1b[?9l\x1b[?1000l\x1b[?1002l\x1b[?1003l\x1b[?1006l\x1b[?2029l\x1b[?1004l\x1b[<99u\x1b[=0;1u\x1b[>4m");
}

// ── the screens zero ssh shows, as maya programs (maya → jaal) ─────────────────────────────
//
// Both are ordinary Elm programs: a Model, messages from keys, the mouse,
// a clock or a task, update() as the only place anything changes, and a
// view() maya draws -- inline, under your prompt, gone when they're done.

namespace mc {  // zero's own colours (Catppuccin Mocha), for maya
constexpr auto crust = maya::Color::hex(0x11111b), mantle = maya::Color::hex(0x181825), surface0 = maya::Color::hex(0x313244),
               text = maya::Color::hex(0xcdd6f4), subtext = maya::Color::hex(0xbac2de), overlay = maya::Color::hex(0x6c7086),
               mauve = maya::Color::hex(0xcba6f7), green = maya::Color::hex(0xa6e3a1), yellow = maya::Color::hex(0xf9e2af),
               blue = maya::Color::hex(0x89b4fa), grey = maya::Color::hex(0xa6adc8);
}  // namespace mc

using client::Known;
using client::load_hosts;
using client::remember_host;

std::string ago(std::int64_t then) { return client::ago_text(then); }

std::optional<Known> picked;  // what the picker chose, when its run ends

/// `zero ssh` with no host: where to? The machines you've been to, newest
/// first; ↑↓ / a click to pick, or type to filter -- or to name a new host.
struct HostPicker {
    struct Model {
        std::vector<Known> hosts;
        std::string typed;
        int sel = 0;
        std::optional<Known> chosen;
    };
    struct Flags {
        std::vector<Known> hosts;
    };
    struct Up {};
    struct Down {};
    struct Pick { int i = -1; };  // -1: the selected one
    struct Type { std::string s; };
    struct Erase {};
    struct Cancel {};
    using Msg = std::variant<Up, Down, Pick, Type, Erase, Cancel>;
    using Cmd = maya::Cmd<Msg>;

    static Cmd init(Model& m, const Flags& f) {
        m.hosts = f.hosts;
        return {};
    }

    static std::vector<Known> shown(const Model& m) {
        std::vector<Known> v;
        for (const auto& k : m.hosts)
            if (m.typed.empty() || k.host.find(m.typed) != std::string::npos) v.push_back(k);
        return v;
    }
    static int rows(const Model& m) { return static_cast<int>(shown(m).size()) + (m.typed.empty() ? 0 : 1); }

    static Cmd update(Model& m, Up) { m.sel = std::max(0, m.sel - 1); return {}; }
    static Cmd update(Model& m, Down) { m.sel = std::min(std::max(0, rows(m) - 1), m.sel + 1); return {}; }
    static Cmd update(Model& m, Type t) { m.typed += t.s; m.sel = 0; return {}; }
    static Cmd update(Model& m, Erase) {
        if (!m.typed.empty()) m.typed.pop_back();
        m.sel = 0;
        return {};
    }
    static Cmd update(Model&, Cancel) { return Cmd::quit(0); }
    static Cmd update(Model& m, Pick p) {
        const int i = p.i < 0 ? m.sel : p.i;
        const auto v = shown(m);
        if (i >= 0 && i < static_cast<int>(v.size())) m.chosen = v[static_cast<std::size_t>(i)];
        else if (i == static_cast<int>(v.size()) && !m.typed.empty()) m.chosen = Known{m.typed, 0, {}};
        else return {};
        picked = m.chosen;  // (the result of the run)
        return Cmd::quit(0);
    }

    static maya::Element view(const Model& m) {
        using namespace maya::dsl;
        std::vector<maya::Element> lines;
        lines.push_back(h(text(" ⚡ zero ssh ", maya::Style{}.with_fg(mc::crust).with_bg(mc::mauve).with_bold()),
                          text("  "),
                          m.typed.empty() ? text(std::string("where to? type a host, or pick one"), maya::Style{}.with_fg(mc::overlay))
                                          : text(m.typed + "▏", maya::Style{}.with_fg(mc::text).with_bold())));
        const auto list = shown(m);
        const int n = rows(m);
        for (int i = 0; i < n; ++i) {
            const bool on = i == m.sel;
            const auto bg = on ? mc::surface0 : maya::Color::default_color();
            std::vector<maya::Element> row;
            row.push_back(text(on ? "▌" : " ", maya::Style{}.with_fg(mc::mauve).with_bg(bg)));
            if (i < static_cast<int>(list.size())) {
                const auto& k = list[static_cast<std::size_t>(i)];
                row.push_back(text(" " + k.host, maya::Style{}.with_fg(on ? mc::text : mc::subtext).with_bg(bg).with_bold(on)));
                row.push_back(text("   " + (k.window.empty() ? std::string{} : k.window + " · ") + ago(k.last_ms),
                                   maya::Style{}.with_fg(mc::overlay).with_bg(bg)));
            } else {
                row.push_back(text(" ＋ connect to " + m.typed, maya::Style{}.with_fg(mc::green).with_bg(bg)));
            }
            lines.push_back(h(std::move(row)));
        }
        if (n == 0) lines.push_back(text("  no machines yet: type one ([user@]host)", maya::Style{}.with_fg(mc::overlay)));
        lines.push_back(text("  ↑↓ pick · ↵ connect · esc cancel", maya::Style{}.with_fg(mc::overlay)));
        return v(std::move(lines));
    }

    static std::optional<Msg> on(const Model&, const maya::KeyEvent& k) {
        if (const auto* s = std::get_if<maya::SpecialKey>(&k.key)) {
            switch (*s) {
                case maya::SpecialKey::Up: case maya::SpecialKey::BackTab: return Up{};
                case maya::SpecialKey::Down: case maya::SpecialKey::Tab: return Down{};
                case maya::SpecialKey::Enter: return Pick{};
                case maya::SpecialKey::Escape: return Cancel{};
                case maya::SpecialKey::Backspace: return Erase{};
                default: return std::nullopt;
            }
        }
        const auto cp = std::get<maya::CharKey>(k.key).codepoint;
        if (k.mods.ctrl && (cp == 'c' || cp == 'd')) return Cancel{};
        if (k.mods.ctrl && cp == 'p') return Up{};
        if (k.mods.ctrl && cp == 'n') return Down{};
        if (k.mods.ctrl || cp <= 0x20 || cp == 0x7f) return std::nullopt;
        std::string s;
        toe::term::append_utf8(s, cp);
        return Type{std::move(s)};
    }
    static std::optional<Msg> on(const Model&, const maya::MouseEvent& e) {
        // the rows: the prompt line is row 0 of the view, the list starts at 1
        if (e.kind != maya::MouseEventKind::Press || e.button != maya::MouseButton::Left) return std::nullopt;
        const int i = e.y.value - 1;
        return i >= 0 ? std::optional<Msg>{Pick{i}} : std::nullopt;
    }
};

std::optional<Known> pick_host() {
    // (the choice is in the final model: the program quits with it, and the
    // run hands it back through Picked)
    picked.reset();
    (void)maya::run<HostPicker>({.mouse = true, .mode = maya::Mode::Inline}, {}, HostPicker::Flags{load_hosts()});
    return picked;
}

/// The dropped connection: a status bar on the last row that counts down to
/// the next try, tries (ssh, as a task off the loop), and says how it went.
/// ↵ tries now, esc stops; it ends when the machine answers.
struct Reconnect {
    struct Flags {
        std::string label, host;
        std::vector<std::string> ping;  // the ssh that asks "are you there?"
    };
    struct Model {
        Flags f;
        int tries = 0;
        int left_ms = 500;   // until the next try
        bool trying = false;
        int frame = 0;
        bool stopped = false, back = false;
    };
    struct Tick {};
    struct Now {};
    struct Stop {};
    struct Answer { int rc = 255; };
    using Msg = std::variant<Tick, Now, Stop, Answer>;
    using Cmd = maya::Cmd<Msg>;
    using Sub = maya::Sub<Msg>;

    static Cmd init(Model& m, const Flags& f) {
        m.f = f;
        return {};
    }

    static void ask(maya::Sink<Msg> sink, std::vector<std::string> ping) {
        std::string ignore;
        sink.send(Answer{run_ssh(ping, &ignore, true)});
    }
    static Cmd try_now(Model& m) {
        m.trying = true;
        ++m.tries;
        return Cmd::task(&Reconnect::ask, m.f.ping);
    }
    static Cmd update(Model& m, Tick) {
        ++m.frame;
        if (m.trying) return {};
        m.left_ms -= 100;
        return m.left_ms <= 0 ? try_now(m) : Cmd{};
    }
    static Cmd update(Model& m, Now) { return m.trying ? Cmd{} : try_now(m); }
    static Cmd update(Model& m, Stop) {
        m.stopped = true;
        return Cmd::quit(1);
    }
    static Cmd update(Model& m, Answer a) {
        m.trying = false;
        if (a.rc != 255) {  // it answers (or wants a password: let the session ask)
            m.back = true;
            return Cmd::quit(0);
        }
        m.left_ms = std::min(1000 * m.tries, 5000);
        return {};
    }
    static Sub subscribe(const Model&) { return Sub::every(std::chrono::milliseconds(100), Tick{}); }

    static maya::Element view(const Model& m) {
        using namespace maya::dsl;
        static constexpr const char* spinner[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
        std::string what;
        maya::Color col = mc::yellow;
        if (m.back) what = "back · reopening your window", col = mc::green;
        else if (m.stopped) what = "stopped · your window keeps running there", col = mc::grey;
        else if (m.trying) what = "reaching " + m.f.host + "…", col = mc::blue;
        else what = std::string(m.tries ? "still unreachable" : "connection lost") + " · reconnecting in " +
                    std::to_string((m.left_ms + 999) / 1000) + "s";
        const bool spin = !m.back && !m.stopped;
        return h(text(" ⚡ " + m.f.label + " ", maya::Style{}.with_fg(mc::crust).with_bg(mc::mauve).with_bold()),
                 text(std::string(" ") + (spin ? spinner[m.frame % 10] : "⟳") + " " + what, maya::Style{}.with_fg(col).with_bg(mc::mantle)),
                 hstack().grow(1).bg(mc::mantle)(),
                 text("↵ now  esc stop ", maya::Style{}.with_fg(mc::overlay).with_bg(mc::mantle)));
    }

    static std::optional<Msg> on(const Model&, const maya::KeyEvent& k) {
        if (const auto* s = std::get_if<maya::SpecialKey>(&k.key)) {
            if (*s == maya::SpecialKey::Enter) return Now{};
            if (*s == maya::SpecialKey::Escape) return Stop{};
            return std::nullopt;
        }
        const auto cp = std::get<maya::CharKey>(k.key).codepoint;
        if (cp == ' ') return Now{};
        if (cp == 'q' || (k.mods.ctrl && (cp == 'c' || cp == 'd'))) return Stop{};
        return std::nullopt;
    }
};

/// Wait for the machine to answer again: true when it does, false when you stopped.
bool reconnect(const std::string& label, const std::string& host, std::vector<std::string> ping) {
    return maya::run<Reconnect>({.mode = maya::Mode::Inline}, {}, Reconnect::Flags{label, host, std::move(ping)}) == 0;
}

/// Where ssh's shared connections live: our private runtime directory, not
/// the world-writable /tmp. None (no sharing, a little slower) if it can't be
/// made private or the socket path would be too long for AF_UNIX: ssh adds
/// a 40-character hash and, while binding, 17 more (macOS allows 104 bytes).
std::vector<std::string> mux_args() {
    if (MAYA_OS_WINDOWS) return {};  // (the Windows OpenSSH has no connection sharing)
    const std::string dir = mp::runtime_dir("zero");
    if (dir.empty() || !mp::ensure_private_dir(dir)) return {};
    if (dir.size() + std::string_view("/ssh-").size() + 40 + 17 >= 104) return {};
    return {"-oControlMaster=auto", "-oControlPath=" + dir + "/ssh-%C", "-oControlPersist=60"};
}

}  // namespace

int ssh(const std::string& host_arg, const std::string& name_arg, const std::string& prefix, bool install) {
    std::string host = host_arg, name = name_arg;
    if (host.empty()) {
        if (!sys::is_terminal(0) || !sys::is_terminal(1)) {
            std::fprintf(stderr, "zero: usage: zero ssh [user@]host [window]\n");
            return 1;
        }
        auto k = pick_host();
        if (!k) return 0;
        host = k->host;
        if (name.empty()) name = k->window;
    }
    // Reuse one connection for the probe and the copy.
    const std::vector<std::string> mux = mux_args();
    // The session itself gets its own connection, with keepalives so a dead
    // network is noticed in seconds instead of minutes.
    const std::vector<std::string> live = {"-oServerAliveInterval=5", "-oServerAliveCountMax=3", "-oConnectTimeout=8"};

    // 1. where is zero over there, and what is the machine?
    std::string where;
    auto probe = mux;
    probe.insert(probe.end(), {host, "uname -sm; command -v zero 2>/dev/null || { test -x ~/.local/bin/zero && echo ~/.local/bin/zero; }"});
    if (run_ssh(probe, &where) == 255) {
        std::fprintf(stderr, "zero: couldn't reach %s\n", host.c_str());
        return 1;
    }
    std::string machine;
    if (const auto nl = where.find('\n'); nl != std::string::npos) {
        machine = where.substr(0, nl);
        where.erase(0, nl + 1);
    }
    while (!where.empty() && (where.back() == '\n' || where.back() == '\r')) where.pop_back();

    // 2. not there: copy ourselves over
    if (where.empty()) {
        if (!install) {
            std::fprintf(stderr, "zero: %s has no zero; drop --no-install to copy this one over\n", host.c_str());
            return 1;
        }
        std::fprintf(stderr, "\x1b[2m[zero]\x1b[0m installing zero on %s → ~/.local/bin/zero\n", host.c_str());
        // Ours, if it's the same kind of machine (a Mac's binary is no use
        // to Linux, nor x86_64's to arm64: don't upload it to find out).
        int rc = 1;
        if (same_platform(machine)) {
            std::ifstream f(sys::self_exe(), std::ios::binary);
            const std::string self{std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
            if (self.empty()) return std::fprintf(stderr, "zero: can't read my own binary\n"), 1;
            auto copy = mux;
            // Only a whole copy that runs, and is this zero, replaces what's
            // there: a dropped connection mid-copy must not leave a broken zero.
            const std::string size = std::to_string(self.size());
            copy.insert(copy.end(), {host, "mkdir -p ~/.local/bin && cat > ~/.local/bin/zero.tmp && "
                                           "test \"$(wc -c < ~/.local/bin/zero.tmp | tr -d ' ')\" = " + size + " && "
                                           "chmod +x ~/.local/bin/zero.tmp && "
                                           "test \"$(~/.local/bin/zero.tmp version)\" = " + quote("zero " ZERO_VERSION) + " && "
                                           "mv ~/.local/bin/zero.tmp ~/.local/bin/zero"});
            rc = run_ssh(copy, nullptr, false, self);
        }
        if (rc != 0) {
            // ours doesn't run there (another OS or arch, an older libc): the
            // release for it, fetched by the machine itself
            std::fprintf(stderr, "\x1b[2m[zero]\x1b[0m fetching the release for %s (%s)\n", host.c_str(),
                         machine.empty() ? "?" : machine.c_str());
            auto fetch = mux;
            fetch.insert(fetch.end(),
                         {host, "rm -f ~/.local/bin/zero.tmp; "
                                "curl -fsSL https://raw.githubusercontent.com/1ay1/zero/main/install.sh 2>/dev/null | sh >/dev/null 2>&1 || "
                                "wget -qO- https://raw.githubusercontent.com/1ay1/zero/main/install.sh 2>/dev/null | sh >/dev/null 2>&1; "
                                "~/.local/bin/zero version >/dev/null"});
            if (run_ssh(fetch, nullptr) != 0) {
                std::fprintf(stderr, "zero: couldn't install zero on %s (no prebuilt binary for it, or no internet there)\n", host.c_str());
                return 1;
            }
        }
        where = "~/.local/bin/zero";
    }

    remember_host(host, name);

    // 3. the session, resumed until you leave it
    const std::string token = new_token();
    const std::string zero = where.starts_with("~") ? where : quote(where);
    const std::string label = name.empty() ? host : name + "@" + host;
    const bool have_tty = sys::is_terminal(0);
    const maya::TtySnapshot saved = maya::TtySnapshot::save();   // whatever a session leaves, put back
    for (int attempt = 0;; ++attempt) {
        std::string cmd = zero + " open --handle " + token;
        if (!name.empty()) cmd += " " + quote(name);
        if (!prefix.empty()) cmd += " --prefix " + quote(prefix);
        // back after a drop: just the last screen or two of history, the rest
        // is already in your scrollback from before
        if (attempt > 0) cmd += " --history " + std::to_string(std::max<int>(2 * sys::tty_size(1).rows, 48));
        auto args = live;
        args.insert(args.end(), {"-t", host, cmd});
        const int rc = run_session(args);
        if (have_tty) saved.restore();  // whatever state the session left
        if (rc != 255) {  // you detached, closed the window, or zero said why
            // mouse reports the terminal sent the remote zero as it left are
            // still on their way: they're not your shell's
            if (have_tty) {
                out("\x1b[?1003l\x1b[?1002l\x1b[?1000l\x1b[?1006l");
                maya::SharedTty::swallow_reports();
            }
            return rc;
        }

        // The connection dropped. Your window is still running over there.
        reset_terminal();
        out("\x1b[J\r\n");  // the dead window's bar goes: it looks clickable, and isn't
        maya::SharedTty::swallow_reports();  // the dead session's last reports
        auto ping = live;
        ping.insert(ping.end(), {"-oBatchMode=yes", host, "true"});
        if (!reconnect(label, host, std::move(ping))) {
            out("\x1b[?25h\x1b[2m[zero]\x1b[0m resume with: zero ssh " + host + (name.empty() ? "" : " " + name) + "\r\n");
            return 0;
        }
        out("\x1b[0m\x1b[2J\x1b[H\x1b[?25h");  // a clean screen for the resumed window
    }
}

}  // namespace zero::remote
