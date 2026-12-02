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

#include <chrono>
#include <cstdio>
#include <cstdlib>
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

int ssh(const std::string& host, const std::string& name, const std::string& prefix, bool install) {
    if (host.empty()) {
        std::fprintf(stderr, "zero: usage: zero ssh [user@]host [window]\n");
        return 1;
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
