#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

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
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0) return "zero";
    return std::string(buf, static_cast<std::size_t>(n));
}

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
        static int held = -1;  // (kept open: the lock lasts as long as this process)
        if (held >= 0) ::close(held);
        held = lfd;
    }
    Fd fd{::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0)};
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
    Fd fd{::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)};
    if (!fd) return std::unexpected(errno_text("socket"));
    if (::connect(fd.get(), reinterpret_cast<const sockaddr*>(&*addr), sizeof *addr) != 0)
        return std::unexpected(errno_text("connect"));
    bigger_buffers(fd.get());
    return fd;
}

Result<Fd> connect_or_spawn_server() {
    auto path = socket_path();
    if (!path) return std::unexpected(path.error());
    if (auto fd = connect_unix(*path)) return fd;

    // No server: start one as a proper daemon (own session, no tty, stdio to
    // the log), then wait for its socket with a bounded poll.
    const std::string exe = self_exe();
    const std::string log = log_path();
    const pid_t pid = ::fork();
    if (pid < 0) return std::unexpected(errno_text("fork"));
    if (pid == 0) {
        ::setsid();
        if (::fork() != 0) ::_exit(0);  // double fork: never a zombie of the client
        const int in = ::open("/dev/null", O_RDONLY);
        const int out = ::open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
        if (in >= 0) ::dup2(in, 0);
        if (out >= 0) { ::dup2(out, 1); ::dup2(out, 2); }
        for (int fd = 3; fd < 256; ++fd) ::close(fd);
        ::execl(exe.c_str(), exe.c_str(), "server", static_cast<char*>(nullptr));
        ::_exit(127);
    }
    int st = 0;
    (void)::waitpid(pid, &st, 0);
    for (int i = 0; i < 200; ++i) {  // up to ~2s
        if (auto fd = connect_unix(*path)) return fd;
        sleep_ms(10);
    }
    return std::unexpected("server did not start; see " + log);
}

}  // namespace zero::sys
