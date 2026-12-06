#include <cerrno>
#include <ctime>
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
#if defined(__APPLE__)
#include <libproc.h>  // proc_name, proc_pidinfo: what /proc says on Linux
#include <util.h>     // forkpty
#else
#include <pty.h>
#endif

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

// What a process is called and where it is: /proc on Linux, libproc on macOS.
namespace {
std::string name_of(pid_t pid) {
    if (pid <= 0) return {};
#if defined(__APPLE__)
    char buf[256];
    const int n = ::proc_name(pid, buf, sizeof buf);
    return n > 0 ? std::string(buf, static_cast<std::size_t>(n)) : std::string{};
#else
    std::ifstream f("/proc/" + std::to_string(pid) + "/comm");
    std::string name;
    std::getline(f, name);
    return name;
#endif
}
std::string cwd_of(pid_t pid) {
    if (pid <= 0) return {};
#if defined(__APPLE__)
    proc_vnodepathinfo vpi{};
    if (::proc_pidinfo(pid, PROC_PIDVNODEPATHINFO, 0, &vpi, sizeof vpi) != static_cast<int>(sizeof vpi)) return {};
    return vpi.pvi_cdir.vip_path;
#else
    char buf[4096];
    const std::string link = "/proc/" + std::to_string(pid) + "/cwd";
    const ssize_t n = ::readlink(link.c_str(), buf, sizeof buf - 1);
    return n > 0 ? std::string(buf, static_cast<std::size_t>(n)) : std::string{};
#endif
}
}  // namespace

std::string foreground_name(int master) { return name_of(::tcgetpgrp(master)); }
std::string process_cwd(pid_t pid) { return cwd_of(pid); }
std::string foreground_cwd(int master) { return cwd_of(::tcgetpgrp(master)); }

namespace {
struct LatLog {
    bool on = false;
    std::string path, buf;
    LatLog() {
        if (const char* d = std::getenv("ZERO_LAT_LOG"); d && *d) {
            on = true;
            path = std::string(d) + "/" + std::to_string(::getpid()) + ".lat";
            buf.reserve(1 << 20);
        }
    }
    ~LatLog() { flush(); }
    void flush() {
        if (!on || buf.empty()) return;
        if (FILE* f = std::fopen(path.c_str(), "a")) {
            std::fwrite(buf.data(), 1, buf.size(), f);
            std::fclose(f);
        }
        buf.clear();
    }
};
LatLog& lat_log() {
    static LatLog l;
    return l;
}
}  // namespace

void lat(const char* tag) noexcept {
    auto& l = lat_log();
    if (!l.on) return;
    timespec ts{};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    l.buf += tag;
    l.buf += ' ';
    l.buf += std::to_string(static_cast<long long>(ts.tv_sec) * 1'000'000'000LL + ts.tv_nsec);
    l.buf += '\n';
    if (l.buf.size() > (1u << 20) - 256) l.flush();
}

proto::Size tty_size(int fd) noexcept {
    winsize ws{};
    if (::ioctl(fd, TIOCGWINSZ, &ws) != 0 || ws.ws_col == 0 || ws.ws_row == 0) return {};
    return {ws.ws_col, ws.ws_row};
}

}  // namespace zero::sys
