#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <pwd.h>
#include <sys/ioctl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>

#include <fstream>
#include <iterator>
#include <pty.h>

#include "zero/sys/sys.hpp"

namespace zero::sys {

namespace {
std::string login_shell() {
    if (const char* s = std::getenv("SHELL"); s && *s) return s;
    if (const passwd* pw = ::getpwuid(::getuid()); pw && pw->pw_shell && *pw->pw_shell) return pw->pw_shell;
    // a static build can't ask NSS: the file, as most systems keep it
    std::ifstream f("/etc/passwd");
    const std::string uid = std::to_string(::getuid());
    for (std::string line; std::getline(f, line);) {
        std::size_t a = 0;
        std::string fields[7];
        for (int i = 0; i < 7; ++i) {
            const std::size_t b = i == 6 ? line.size() : line.find(':', a);
            if (b == std::string::npos) break;
            fields[i] = line.substr(a, b - a);
            a = b + 1;
        }
        if (fields[2] == uid && !fields[6].empty()) return fields[6];
    }
    return "/bin/sh";
}
}  // namespace

Result<Spawned> spawn_pty(const SpawnSpec& spec) {
    winsize ws{};
    ws.ws_col = spec.size.cols;
    ws.ws_row = spec.size.rows;

    // Build everything the child needs BEFORE fork: after fork only
    // async-signal-safe calls are allowed.
    std::vector<std::string> argv = spec.argv;
    std::string arg0;
    if (argv.empty()) {
        argv.push_back(login_shell());
        // A leading '-' makes the shell a login shell, like a fresh terminal.
        const auto slash = argv[0].rfind('/');
        arg0 = "-" + argv[0].substr(slash == std::string::npos ? 0 : slash + 1);
    }
    std::vector<char*> cargv;
    for (auto& a : argv) cargv.push_back(a.data());
    cargv.push_back(nullptr);
    const std::string path = argv[0];
    if (!arg0.empty()) cargv[0] = arg0.data();

    int master = -1;
    const pid_t pid = ::forkpty(&master, nullptr, nullptr, &ws);
    if (pid < 0) return std::unexpected(errno_text("forkpty"));

    if (pid == 0) {
        // child
        for (const auto& kv : spec.env) ::putenv(const_cast<char*>(kv.c_str()));
        if (!spec.cwd.empty() && ::chdir(spec.cwd.c_str()) != 0) {
            if (const char* home = std::getenv("HOME")) (void)::chdir(home);
        }
        // Restore what a daemon may have changed.
        ::signal(SIGPIPE, SIG_DFL);
        ::signal(SIGCHLD, SIG_DFL);
        ::signal(SIGHUP, SIG_DFL);
        ::signal(SIGINT, SIG_DFL);
        ::signal(SIGTERM, SIG_DFL);
        ::signal(SIGWINCH, SIG_DFL);
        sigset_t none;
        sigemptyset(&none);
        ::sigprocmask(SIG_SETMASK, &none, nullptr);
        ::execvp(path.c_str(), cargv.data());
        const char msg[] = "zero: exec failed\n";
        (void)::write(2, msg, sizeof msg - 1);
        ::_exit(127);
    }

    Spawned s{Fd{master}, pid};
    set_nonblocking(master);
    set_cloexec(master);
    return s;
}

bool set_pty_size(int master, proto::Size size) noexcept {
    winsize ws{};
    ws.ws_col = size.cols;
    ws.ws_row = size.rows;
    return ::ioctl(master, TIOCSWINSZ, &ws) == 0;
}

pid_t foreground_pgrp(int master) noexcept {
    return ::tcgetpgrp(master);
}

std::string foreground_name(int master) {
    const pid_t pg = ::tcgetpgrp(master);
    if (pg <= 0) return {};
    std::ifstream f("/proc/" + std::to_string(pg) + "/comm");
    std::string name;
    std::getline(f, name);
    return name;
}

std::string process_cwd(pid_t pid) {
    if (pid <= 0) return {};
    char buf[4096];
    const std::string link = "/proc/" + std::to_string(pid) + "/cwd";
    const ssize_t n = ::readlink(link.c_str(), buf, sizeof buf - 1);
    return n > 0 ? std::string(buf, static_cast<std::size_t>(n)) : std::string{};
}

std::string foreground_cwd(int master) {
    const pid_t pg = ::tcgetpgrp(master);
    if (pg <= 0) return {};
    char buf[4096];
    const std::string link = "/proc/" + std::to_string(pg) + "/cwd";
    const ssize_t n = ::readlink(link.c_str(), buf, sizeof buf - 1);
    return n > 0 ? std::string(buf, static_cast<std::size_t>(n)) : std::string{};
}

proto::Size tty_size(int fd) noexcept {
    winsize ws{};
    if (::ioctl(fd, TIOCGWINSZ, &ws) != 0 || ws.ws_col == 0 || ws.ws_row == 0) return {};
    return {ws.ws_col, ws.ws_row};
}

void drain_reports(int fd) noexcept {
    char buf[4096];
    for (int waited = 0; waited < 300;) {
        pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, 40) <= 0) break;  // quiet: nothing more on its way
        if (::read(fd, buf, sizeof buf) <= 0) break;
        waited += 40;
    }
    ::tcflush(fd, TCIFLUSH);
}

// ── the tty, given back on every way out ────────────────────────────────────────────────
//
// A clean exit restores the termios from RawMode's destructor and the modes
// from the client's release(); INT/TERM/HUP come through the event loop to
// the same place. That leaves the abrupt ways out -- a crash, an abort, an
// assertion: there, a signal handler does the same (async-signal-safe: a
// saved termios, a fixed string, write(2)), then lets the signal take the
// process as it would have. The terminal's keys -- ⌃Q, Esc, ⌃C, ⌃Z --
// work afterwards, whatever happened to zero.

namespace {
int g_tty_fd = -1;
termios g_tty_saved{};
volatile sig_atomic_t g_tty_armed = 0;
constexpr int kFatal[] = {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT, SIGQUIT, SIGTRAP, SIGSYS};
struct sigaction g_old[std::size(kFatal)]{};
// what release() undoes, minus what needs state: the region, modes, mouse, keyboard
constexpr char kTtyReset[] =
    "\x1b[?2026l\x1b[r\x1b[0m\x1b[?1049l\x1b[?25h\x1b[0 q\x1b[?2004l\x1b[?1l\x1b>"
    "\x1b[?9l\x1b[?1000l\x1b[?1002l\x1b[?1003l\x1b[?1006l\x1b[?2029l\x1b[?1004l\x1b[<99u\x1b[=0;1u\x1b[>4m\r\n";

void tty_rescue(int sig, siginfo_t* info, void*) {
    if (g_tty_armed) {
        g_tty_armed = 0;
        (void)!::write(1, kTtyReset, sizeof kTtyReset - 1);
        ::tcsetattr(g_tty_fd, TCSAFLUSH, &g_tty_saved);
    }
    // ...and on to whoever had the signal before (the default: a core and
    // the right exit status; a sanitizer: its report). A real fault re-runs
    // the instruction when we return, which lands there with the details;
    // a signal that was sent (kill, abort) is sent again.
    for (std::size_t i = 0; i < std::size(kFatal); ++i)
        if (kFatal[i] == sig) ::sigaction(sig, &g_old[i], nullptr);
    const bool fault = (sig == SIGSEGV || sig == SIGBUS || sig == SIGFPE || sig == SIGILL) && info && info->si_code > 0;
    if (!fault) ::raise(sig);
}
}  // namespace

RawMode::RawMode(int fd) : fd_{fd} {
    static_assert(sizeof(termios) <= sizeof(saved_));
    termios t{};
    if (::tcgetattr(fd, &t) != 0) return;
    std::memcpy(saved_, &t, sizeof t);
    g_tty_fd = fd;
    g_tty_saved = t;
    g_tty_armed = 1;
    for (std::size_t i = 0; i < std::size(kFatal); ++i) {
        struct sigaction sa{};
        sa.sa_sigaction = tty_rescue;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_NODEFER | SA_SIGINFO;
        ::sigaction(kFatal[i], &sa, &g_old[i]);
    }
    ::cfmakeraw(&t);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    ok_ = ::tcsetattr(fd, TCSANOW, &t) == 0;
}

void RawMode::restore() noexcept {
    g_tty_armed = 0;
    if (!ok_) return;
    termios t;
    std::memcpy(&t, saved_, sizeof t);
    ::tcsetattr(fd_, TCSAFLUSH, &t);
    ok_ = false;
}

RawMode::~RawMode() { restore(); }

}  // namespace zero::sys
