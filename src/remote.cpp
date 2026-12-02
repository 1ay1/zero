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
#include <sys/stat.h>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <random>
#include <string>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include <vector>

#include "zero/oneshot.hpp"
#include "zero/sys/sys.hpp"

namespace zero::remote {

namespace {

std::string quote(const std::string& s) {
    std::string q = "'";
    for (char c : s) q += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return q + "'";
}

/// The ssh to run: $ZERO_SSH (tests use a stand-in), else ssh.
const char* ssh_bin() {
    const char* e = std::getenv("ZERO_SSH");
    return e && *e ? e : "ssh";
}

/// Run ssh with args; stdin from `in_fd` (-1 = /dev/null), stdout into `out`
/// if given, stderr dropped if `quiet`. Returns its exit status.
int run_ssh(const std::vector<std::string>& args, int in_fd, std::string* out, bool quiet = false) {
    int pipefd[2] = {-1, -1};
    if (out && ::pipe(pipefd) != 0) return -1;
    const pid_t pid = ::fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        const int in = in_fd >= 0 ? in_fd : ::open("/dev/null", O_RDONLY);
        ::dup2(in, 0);
        if (out) {
            ::dup2(pipefd[1], 1);
            ::close(pipefd[0]);
        }
        if (quiet) ::dup2(::open("/dev/null", O_WRONLY), 2);
        std::vector<char*> argv;
        argv.push_back(const_cast<char*>(ssh_bin()));
        for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        ::execvp(ssh_bin(), argv.data());
        ::_exit(127);
    }
    if (out) {
        ::close(pipefd[1]);
        char buf[4096];
        ssize_t n;
        while ((n = ::read(pipefd[0], buf, sizeof buf)) > 0) out->append(buf, static_cast<std::size_t>(n));
        ::close(pipefd[0]);
    }
    int st = 0;
    while (::waitpid(pid, &st, 0) < 0) {}
    return WIFEXITED(st) ? WEXITSTATUS(st) : 255;
}

/// Run the interactive session: ssh owns the terminal until it ends.
int run_session(const std::vector<std::string>& args) {
    const pid_t pid = ::fork();
    if (pid < 0) return 255;
    if (pid == 0) {
        std::vector<char*> argv;
        argv.push_back(const_cast<char*>(ssh_bin()));
        for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        ::execvp(ssh_bin(), argv.data());
        ::_exit(127);
    }
    // ssh gets the keyboard's signals; we just wait
    struct sigaction ign{}, old_int{}, old_quit{};
    ign.sa_handler = SIG_IGN;
    ::sigaction(SIGINT, &ign, &old_int);
    ::sigaction(SIGQUIT, &ign, &old_quit);
    int st = 0;
    while (::waitpid(pid, &st, 0) < 0) {}
    ::sigaction(SIGINT, &old_int, nullptr);
    ::sigaction(SIGQUIT, &old_quit, nullptr);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 255;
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

void out(std::string_view s) { sys::write_all(1, s.data(), s.size()); }

/// Whatever the remote zero left set on this terminal (it couldn't clean up:
/// the connection was gone), undone: region, modes, mouse, keyboard flags.
void reset_terminal() {
    out("\x1b[?2026l\x1b[r\x1b[0m\x1b[?1049l\x1b[?25h\x1b[0 q\x1b[?2004l\x1b[?1l\x1b>"
        "\x1b[?9l\x1b[?1000l\x1b[?1002l\x1b[?1003l\x1b[?1006l\x1b[?1004l\x1b[<99u\x1b[=0;1u");
}

/// The status line, on the terminal's last row: zero's bar, saying what's up.
void status(const std::string& where, const std::string& what, std::uint32_t colour, bool spin, int frame) {
    const proto::Size sz = sys::tty_size(1);
    const int cols = sz.cols ? sz.cols : 80, rows = sz.rows ? sz.rows : 24;
    static constexpr const char* spinner[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
    const auto rgb = [](std::uint32_t c, bool fg) {
        return std::string("\x1b[") + (fg ? "38" : "48") + ";2;" + std::to_string(c >> 16) + ";" +
               std::to_string((c >> 8) & 255) + ";" + std::to_string(c & 255) + "m";
    };
    const std::string pill = " ⚡ " + where + " ";
    const std::string msg = std::string(" ") + (spin ? spinner[frame % 10] : "⟳") + " " + what;
    const std::string keys = "↵ now  esc stop ";
    auto width = [](std::string_view s) {
        int w = 0;
        for (unsigned char c : s) w += (c & 0xc0) != 0x80;
        return w;
    };
    const int pad = std::max(1, cols - width(pill) - width(msg) - width(keys) - 1);
    std::string line = "\x1b[?25l\x1b[" + std::to_string(rows) + ";1H\x1b[0m";
    line += rgb(0x11111b, true) + rgb(0xcba6f7, false) + "\x1b[1m" + pill + "\x1b[0m";
    line += rgb(0x181825, false) + rgb(colour, true) + msg + std::string(static_cast<std::size_t>(pad), ' ');
    line += rgb(0x6c7086, true) + keys + "\x1b[K\x1b[0m";
    out(line);
}

// ── the machines you've been to ───────────────────────────────────────────

struct Known {
    std::string host;
    std::int64_t last_ms = 0;
    std::string window;  // the window you asked for, if any
};

std::string hosts_path() {
    if (const char* s = std::getenv("ZERO_SOCKET"); s && *s) return std::string(s) + ".hosts";
    if (const char* x = std::getenv("XDG_STATE_HOME"); x && *x) return std::string(x) + "/zero/hosts";
    if (const char* h = std::getenv("HOME"); h && *h) return std::string(h) + "/.local/state/zero/hosts";
    return {};
}

std::vector<Known> load_hosts() {
    std::vector<Known> out;
    std::ifstream f(hosts_path());
    std::string line;
    while (std::getline(f, line)) {
        const auto a = line.find('\t'), b = line.find('\t', a == line.npos ? a : a + 1);
        if (a == line.npos || b == line.npos) continue;
        Known k{line.substr(0, a), 0, line.substr(b + 1)};
        std::from_chars(line.data() + a + 1, line.data() + b, k.last_ms);
        if (!k.host.empty()) out.push_back(std::move(k));
    }
    std::ranges::sort(out, [](const Known& x, const Known& y) { return x.last_ms > y.last_ms; });
    return out;
}

void remember_host(const std::string& host, const std::string& window) {
    const std::string p = hosts_path();
    if (p.empty()) return;
    auto hosts = load_hosts();
    std::erase_if(hosts, [&](const Known& k) { return k.host == host; });
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    hosts.insert(hosts.begin(), {host, now, window});
    if (hosts.size() > 30) hosts.resize(30);
    for (std::size_t i = 1; i < p.size(); ++i)
        if (p[i] == '/') ::mkdir(p.substr(0, i).c_str(), 0700);
    std::ofstream f(p + ".tmp", std::ios::trunc);
    for (const auto& k : hosts) f << k.host << '\t' << k.last_ms << '\t' << k.window << '\n';
    f.close();
    std::rename((p + ".tmp").c_str(), p.c_str());
}

std::string ago(std::int64_t then) {
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const auto s = (now - then) / 1000;
    if (s < 60) return "just now";
    if (s < 3600) return std::to_string(s / 60) + "m ago";
    if (s < 86400) return std::to_string(s / 3600) + "h ago";
    return std::to_string(s / 86400) + "d ago";
}

/// `zero ssh` with no host: where to? The machines you've been to, newest
/// first; ↑↓ / click to pick, or type to filter -- or to name a new host.
/// Drawn inline, under your prompt, and gone when you've chosen.
std::optional<Known> pick_host() {
    const auto hosts = load_hosts();
    sys::RawMode raw{0};
    if (!raw.active()) return std::nullopt;
    std::string typed;
    int sel = 0, drawn = 0;
    out("\x1b[?25l\x1b[?1000h\x1b[?1006h");
    const auto rgb = [](std::uint32_t c, bool fg) {
        return std::string("\x1b[") + (fg ? "38" : "48") + ";2;" + std::to_string(c >> 16) + ";" +
               std::to_string((c >> 8) & 255) + ";" + std::to_string(c & 255) + "m";
    };
    std::vector<Known> shown;
    int top_row = 0;  // the screen row (1-based) of the first list line, for clicks
    bool asked = false;
    for (;;) {
        shown.clear();
        for (const auto& k : hosts)
            if (typed.empty() || k.host.find(typed) != std::string::npos) shown.push_back(k);
        const int n = static_cast<int>(shown.size()) + (typed.empty() ? 0 : 1);  // + "connect to <typed>"
        sel = std::clamp(sel, 0, std::max(0, n - 1));
        // redraw in place
        std::string s;
        if (drawn) s += "\x1b[" + std::to_string(drawn) + "F";
        s += "\r\x1b[J";
        s += rgb(0x11111b, true) + rgb(0xcba6f7, false) + "\x1b[1m ⚡ zero ssh \x1b[0m  ";
        s += "\x1b[1m" + (typed.empty() ? std::string("\x1b[2mwhere to? type a host, or pick one") : typed + "▏") + "\x1b[0m\r\n";
        int lines = 1;
        for (int i = 0; i < n; ++i) {
            const bool on = i == sel;
            s += on ? rgb(0x313244, false) + rgb(0xcba6f7, true) + "▌" : std::string(" ");
            if (i < static_cast<int>(shown.size())) {
                const auto& k = shown[static_cast<std::size_t>(i)];
                s += rgb(on ? 0xcdd6f4 : 0xbac2de, true) + (on ? "\x1b[1m" : "") + " " + k.host + "\x1b[22m";
                s += rgb(0x6c7086, true) + "   " + (k.window.empty() ? "" : k.window + " · ") + ago(k.last_ms);
            } else {
                s += rgb(0xa6e3a1, true) + " ＋ connect to " + typed;
            }
            s += "\x1b[K\x1b[0m\r\n";
            ++lines;
        }
        if (n == 0) {
            s += "\x1b[2m  no machines yet: type one ([user@]host)\x1b[0m\r\n";
            ++lines;
        }
        s += "\x1b[2m  ↑↓ pick · ↵ connect · esc cancel\x1b[0m";
        out(s);
        drawn = lines;
        if (!asked) {  // where the list starts, for mouse clicks; the reply comes with the keys
            out("\x1b[6n");
            asked = true;
        }

        char buf[128];
        const ssize_t r = ::read(0, buf, sizeof buf - 1);
        if (r <= 0) break;
        std::string got(buf, static_cast<std::size_t>(r));
        // a cursor report (ours) mixed in with what you typed: take it out
        if (const auto at = got.find("\x1b["); at != got.npos) {
            const auto end = got.find('R', at);
            if (end != got.npos && got.find_first_not_of("0123456789;", at + 2) == end) {
                int row = 0;
                std::from_chars(got.data() + at + 2, got.data() + end, row);
                top_row = row - drawn + 1;
                got.erase(at, end - at + 1);
            }
        }
        if (got.empty()) continue;
        std::memcpy(buf, got.data(), got.size());
        buf[got.size()] = 0;
        const std::string_view in(buf, got.size());
        const auto finish = [&](std::optional<Known> k) {
            out("\x1b[" + std::to_string(drawn - 1) + "F\r\x1b[J\x1b[?1000l\x1b[?1006l\x1b[?25h");
            return k;
        };
        const auto choose = [&](int i) -> std::optional<Known> {
            if (i < static_cast<int>(shown.size())) return shown[static_cast<std::size_t>(i)];
            if (!typed.empty()) return Known{typed, 0, {}};
            return std::nullopt;
        };
        if (in.starts_with("\x1b[<")) {  // a click on a row
            int b = 0, x = 0, y = 0;
            if (std::sscanf(buf, "\x1b[<%d;%d;%d", &b, &x, &y) == 3 && in.back() == 'M' && (b & 3) == 0) {
                const int i = y - top_row;
                if (i >= 0 && i < n) return finish(choose(i));
            }
            continue;
        }
        if (in == "\x1b" || in == "\x03") return finish(std::nullopt);
        if (in == "\x1b[A" || in == "\x1bOA" || in == "\x10") --sel;
        else if (in == "\x1b[B" || in == "\x1bOB" || in == "\x0e" || in == "\t") ++sel;
        else if (in == "\r" || in == "\n") {
            if (n > 0) return finish(choose(sel));
        } else if (in == "\x7f" || in == "\x08") {
            if (!typed.empty()) typed.pop_back();
            sel = 0;
        } else if (in[0] != 0x1b) {
            for (char c : in)
                if (static_cast<unsigned char>(c) > 0x20 && c != 0x7f) typed += c;
            sel = 0;
        }
    }
    out("\x1b[?1000l\x1b[?1006l\x1b[?25h\r\n");
    return std::nullopt;
}

enum class Wait { retry, now, stop };

/// Wait `ms` for a key: ↵ retries now, esc / q / ⌃C stops. The status line
/// animates while it waits.
Wait wait_keys(int ms, const std::string& where, const std::string& what_prefix, int& frame) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count();
        if (left <= 0) return Wait::retry;
        const int secs = static_cast<int>((left + 999) / 1000);
        status(where, what_prefix + " · reconnecting in " + std::to_string(secs) + "s", 0xf9e2af, true, frame++);
        pollfd p{0, POLLIN, 0};
        if (::poll(&p, 1, static_cast<int>(std::min<long long>(left, 100))) > 0) {
            char buf[64];
            const ssize_t n = ::read(0, buf, sizeof buf);
            for (ssize_t i = 0; i < n; ++i) {
                if (buf[i] == '\r' || buf[i] == '\n' || buf[i] == ' ') return Wait::now;
                if (buf[i] == 0x1b || buf[i] == 'q' || buf[i] == 0x03 || buf[i] == 0x04) return Wait::stop;
            }
        }
    }
}

}  // namespace

int ssh(const std::string& host_arg, const std::string& name_arg, const std::string& prefix, bool install) {
    std::string host = host_arg, name = name_arg;
    if (host.empty()) {
        if (!::isatty(0) || !::isatty(1)) {
            std::fprintf(stderr, "zero: usage: zero ssh [user@]host [window]\n");
            return 1;
        }
        auto k = pick_host();
        if (!k) return 0;
        host = k->host;
        if (name.empty()) name = k->window;
    }
    // Reuse one connection for the probe and the copy.
    const std::string ctl = "-oControlPath=/tmp/zero-ssh-%C";
    const std::vector<std::string> mux = {"-oControlMaster=auto", ctl, "-oControlPersist=60"};
    // The session itself gets its own connection, with keepalives so a dead
    // network is noticed in seconds instead of minutes.
    const std::vector<std::string> live = {"-oServerAliveInterval=5", "-oServerAliveCountMax=3", "-oConnectTimeout=8"};

    // 1. where is zero over there?
    std::string where;
    auto probe = mux;
    probe.insert(probe.end(), {host, "command -v zero 2>/dev/null || { test -x ~/.local/bin/zero && echo ~/.local/bin/zero; }"});
    if (run_ssh(probe, -1, &where) == 255) {
        std::fprintf(stderr, "zero: couldn't reach %s\n", host.c_str());
        return 1;
    }
    while (!where.empty() && (where.back() == '\n' || where.back() == '\r')) where.pop_back();

    // 2. not there: copy ourselves over
    if (where.empty()) {
        if (!install) {
            std::fprintf(stderr, "zero: %s has no zero; drop --no-install to copy this one over\n", host.c_str());
            return 1;
        }
        std::fprintf(stderr, "\x1b[2m[zero]\x1b[0m installing zero on %s → ~/.local/bin/zero\n", host.c_str());
        const int self = ::open(sys::self_exe().c_str(), O_RDONLY);
        if (self < 0) return std::fprintf(stderr, "zero: can't read my own binary\n"), 1;
        auto copy = mux;
        copy.insert(copy.end(), {host, "mkdir -p ~/.local/bin && cat > ~/.local/bin/zero.tmp && chmod +x ~/.local/bin/zero.tmp && "
                                       "mv ~/.local/bin/zero.tmp ~/.local/bin/zero && ~/.local/bin/zero version >/dev/null"});
        const int rc = run_ssh(copy, self, nullptr);
        ::close(self);
        if (rc != 0) {
            std::fprintf(stderr, "zero: install failed (is the remote the same OS/arch? build with -DZERO_STATIC=ON)\n");
            return 1;
        }
        where = "~/.local/bin/zero";
    }

    remember_host(host, name);

    // 3. the session, resumed until you leave it
    const std::string token = new_token();
    const std::string zero = where.starts_with("~") ? where : quote(where);
    const std::string label = name.empty() ? host : name + "@" + host;
    termios saved{};
    const bool have_tty = ::tcgetattr(0, &saved) == 0;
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
        if (have_tty) ::tcsetattr(0, TCSANOW, &saved);  // whatever state the session left
        if (rc != 255) return rc;  // you detached, closed the window, or zero said why

        // The connection dropped. Your window is still running over there.
        reset_terminal();
        out("\r\n");
        sys::RawMode raw{0};
        int frame = 0, tries = 0;
        for (;;) {
            const int delay = tries == 0 ? 500 : std::min(1000 * tries, 5000);
            const Wait w = wait_keys(delay, label, tries ? "still unreachable" : "connection lost", frame);
            if (w == Wait::stop) {
                status(label, "stopped · your window keeps running there", 0xa6adc8, false, 0);
                out("\r\n\x1b[?25h\x1b[2m[zero]\x1b[0m resume with: zero ssh " + host + (name.empty() ? "" : " " + name) + "\r\n");
                return 0;
            }
            ++tries;
            status(label, "reaching " + host + "…", 0x89b4fa, true, frame++);
            auto ping = live;
            ping.insert(ping.end(), {"-oBatchMode=yes", host, "true"});
            std::string ignore;
            const int prc = run_ssh(ping, -1, &ignore, true);
            if (prc == 0 || prc != 255) break;  // it answers (or wants a password: let the session ask)
        }
        status(label, "back · reopening your window", 0xa6e3a1, false, 0);
        out("\x1b[0m\x1b[2J\x1b[H\x1b[?25h");  // a clean screen for the resumed window
    }
}

}  // namespace zero::remote
