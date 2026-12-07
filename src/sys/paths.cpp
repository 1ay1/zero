#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <mach-o/dyld.h>  // _NSGetExecutablePath
#endif

#include "zero/sys/sys.hpp"

namespace zero::sys {

namespace {
std::string runtime_dir() {
    if (const char* x = std::getenv("XDG_RUNTIME_DIR"); x && *x) return std::string(x) + "/zero";
    return "/tmp/zero-" + std::to_string(::getuid());
}

Result<sockaddr_un> make_addr(const std::string& path) {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof a.sun_path) return std::unexpected("socket path too long: " + path);
    std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
    return a;
}

void sleep_ms(long ms) {
    timespec ts{ms / 1000, (ms % 1000) * 1000000L};
    ::nanosleep(&ts, nullptr);
}
}  // namespace

Result<std::string> socket_path() {
    if (const char* s = std::getenv("ZERO_SOCKET"); s && *s) return std::string(s);
    const std::string dir = runtime_dir();
    if (::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) return std::unexpected(errno_text(dir.c_str()));
    struct stat st{};
    if (::stat(dir.c_str(), &st) != 0) return std::unexpected(errno_text(dir.c_str()));
    if (st.st_uid != ::getuid() || (st.st_mode & 077) != 0)
        return std::unexpected(dir + " is not private to you; refusing to use it");
    return dir + "/default.sock";
}

std::string log_path() {
    auto s = socket_path();
    return s ? *s + ".log" : "/dev/null";
}

std::string self_exe() {
    char buf[PATH_MAX];
#if defined(__APPLE__)
    std::uint32_t size = sizeof buf;
    char real[PATH_MAX];
    if (::_NSGetExecutablePath(buf, &size) != 0 || !::realpath(buf, real)) return "zero";
    std::string p(real);
#else
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0) return "zero";
    std::string p(buf, static_cast<std::size_t>(n));
#endif
    // replaced since it started (an upgrade): the path is the new binary's
    if (constexpr std::string_view gone = " (deleted)"; p.ends_with(gone)) p.resize(p.size() - gone.size());
    return p;
}

Fd unix_socket(bool nonblocking) noexcept {
#if defined(SOCK_CLOEXEC) && defined(SOCK_NONBLOCK)
    return Fd{::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | (nonblocking ? SOCK_NONBLOCK : 0), 0)};
#else  // (macOS: no flags on socket(2))
    Fd fd{::socket(AF_UNIX, SOCK_STREAM, 0)};
    if (fd) {
        set_cloexec(fd.get());
        if (nonblocking) set_nonblocking(fd.get());
        const int one = 1;
        ::setsockopt(fd.get(), SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
    }
    return fd;
#endif
}

int accept_unix(int listen_fd) noexcept {
#if defined(__linux__)
    return ::accept4(listen_fd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
#else
    const int fd = ::accept(listen_fd, nullptr, nullptr);
    if (fd >= 0) {
        set_cloexec(fd);
        set_nonblocking(fd);
        const int one = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
    }
    return fd;
#endif
}

namespace {
int g_lock_fd = -1;  // the server's lock on its socket (listen_unix)
}  // namespace

int server_lock_fd() noexcept { return g_lock_fd; }
void adopt_server_lock(int fd) noexcept { g_lock_fd = fd; }

Result<Fd> listen_unix(const std::string& path) {
    auto addr = make_addr(path);
    if (!addr) return std::unexpected(addr.error());
    // One server per socket, ever. Two can start at once (two terminals
    // reconnecting after a crash, each starting one): without this, both
    // find no one answering, the second unlinks the first's fresh socket, and
    // both bring back the same windows. The lock is held for the server's
    // life (close-on-exec: shells never inherit it) and dies with it.
    {
        const std::string lock = path + ".lock";
        const int lfd = ::open(lock.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (lfd < 0) return std::unexpected(errno_text("open lock"));
        if (::flock(lfd, LOCK_EX | LOCK_NB) != 0) {
            ::close(lfd);
            return std::unexpected("a server is already starting on " + path);
        }
        if (g_lock_fd >= 0) ::close(g_lock_fd);
        g_lock_fd = lfd;  // (kept open: the lock lasts as long as this process)
    }
    Fd fd = unix_socket(true);
    if (!fd) return std::unexpected(errno_text("socket"));
    // A stale socket from a crashed server: only unlink it if nobody answers.
    if (auto probe = connect_unix(path); probe) return std::unexpected("a server is already listening on " + path);
    ::unlink(path.c_str());
    const mode_t old = ::umask(077);
    const int rc = ::bind(fd.get(), reinterpret_cast<const sockaddr*>(&*addr), sizeof *addr);
    ::umask(old);
    if (rc != 0) return std::unexpected(errno_text("bind"));
    if (::listen(fd.get(), 64) != 0) return std::unexpected(errno_text("listen"));
    return fd;
}

void bigger_buffers(int fd) noexcept {
    const int sz = 1 << 20;
    ::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sz, sizeof sz);
    ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &sz, sizeof sz);
}

Result<Fd> connect_unix(const std::string& path) {
    auto addr = make_addr(path);
    if (!addr) return std::unexpected(addr.error());
    Fd fd = unix_socket(false);
    if (!fd) return std::unexpected(errno_text("socket"));
    if (::connect(fd.get(), reinterpret_cast<const sockaddr*>(&*addr), sizeof *addr) != 0)
        return std::unexpected(errno_text("connect"));
    bigger_buffers(fd.get());
    return fd;
}

namespace {

/// Write the greeting on `fd` and read the server's: true when it's this
/// version's; "" error when it's another version's (it answered, it's zero).
std::expected<void, std::string> greet(int fd) {
    const std::string hs = proto::greeting();
    if (!write_all(fd, hs.data(), hs.size())) return std::unexpected(std::string("server closed the connection"));
    std::string got;
    char buf[16];
    while (got.size() < 16) {
        pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, 3000) <= 0) return std::unexpected(std::string("server didn't answer"));
        const ssize_t n = ::read(fd, buf, 16 - got.size());
        if (n <= 0) return std::unexpected(std::string("server closed the connection"));
        got.append(buf, static_cast<std::size_t>(n));
    }
    if (got.compare(0, 8, std::string(proto::kMagic, 8)) != 0) return std::unexpected(std::string("not a zero server"));
    if (got != hs) return std::unexpected(std::string{});  // another version
    return {};
}

}  // namespace

Result<void> hand_over(const std::string& path) {
    // Ask (frozen: any version understands), then wait for this version to
    // answer on the same socket -- the server execs this binary, keeping its
    // shells; nothing is closed. A server too old to know the request just
    // drops the connection: no answer in time.
    {
        auto fd = connect_unix(path);
        if (!fd) return std::unexpected(std::string("no server running"));
        const std::string req = proto::handoff_request(self_exe());
        if (!write_all(fd->get(), req.data(), req.size())) return std::unexpected(std::string("server closed the connection"));
    }
    for (int i = 0; i < 300; ++i) {  // up to ~3 s
        if (auto fd = connect_unix(path)) {
            if (auto ok = greet(fd->get())) return {};
        }
        sleep_ms(10);
    }
    return std::unexpected(std::string("it didn't restart as this zero (a zero from before upgrades kept windows can't)"));
}

Result<Fd> connect_server() {
    auto path = socket_path();
    if (!path) return std::unexpected(path.error());
    auto fd = connect_or_spawn_server();
    if (!fd) return fd;
    auto ok = greet(fd->get());
    if (ok) return fd;
    if (!ok.error().empty()) return std::unexpected(ok.error());
    // another version is running: it hands its windows over to this one
    if (auto h = hand_over(*path); !h)
        return std::unexpected("the running server is another version of zero; " + h.error() +
                               ". `zero kill-server` stops it (its windows close)");
    auto again = connect_unix(*path);
    if (!again) return std::unexpected(again.error());
    if (auto g = greet(again->get()); !g) return std::unexpected(g.error().empty() ? std::string("version mismatch") : g.error());
    return again;
}

Result<Fd> connect_or_spawn_server() {
    auto path = socket_path();
    if (!path) return std::unexpected(path.error());
    if (auto fd = connect_unix(*path)) return fd;

    // No server: start one as a proper daemon (own session, no tty, stdio to
    // the log). It says when it listens: one byte down a pipe it inherits
    // (ZERO_READY_FD), closed by its exit if it never does -- so this waits
    // exactly as long as it takes, not a polling step more. (Before any
    // loop runs: the client has nothing else to do yet.)
    const std::string exe = self_exe();
    const std::string log = log_path();
    int ready[2];
    if (::pipe(ready) != 0) return std::unexpected(errno_text("pipe"));
    set_cloexec(ready[0]);
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(ready[0]);
        ::close(ready[1]);
        return std::unexpected(errno_text("fork"));
    }
    if (pid == 0) {
        ::setsid();
        if (::fork() != 0) ::_exit(0);  // double fork: never a zombie of the client
        const int in = ::open("/dev/null", O_RDONLY);
        const int out = ::open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
        if (in >= 0) ::dup2(in, 0);
        if (out >= 0) { ::dup2(out, 1); ::dup2(out, 2); }
        if (ready[1] != 3) {
            ::dup2(ready[1], 3);
            ::close(ready[1]);
        }
        for (int fd = 4; fd < 256; ++fd) ::close(fd);
        ::setenv("ZERO_READY_FD", "3", 1);
        ::execl(exe.c_str(), exe.c_str(), "server", static_cast<char*>(nullptr));
        ::_exit(127);
    }
    ::close(ready[1]);
    int st = 0;
    while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {}  // (the middle child: gone at once)
    pollfd p{ready[0], POLLIN, 0};
    while (::poll(&p, 1, 5000) < 0 && errno == EINTR) {}
    char b = 0;
    const bool said = ::read(ready[0], &b, 1) == 1;
    ::close(ready[0]);
    if (said)
        if (auto fd = connect_unix(*path)) return fd;
    // (it exited first: another server won the race to start, or it failed)
    if (auto fd = connect_unix(*path)) return fd;
    return std::unexpected("server did not start; see " + log);
}

}  // namespace zero::sys
