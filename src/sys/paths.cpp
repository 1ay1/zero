// Where things are, the server's socket, and starting a server: all
// through maya (maya::platform: local sockets, the session's directories,
// a detached daemon, a file lock).

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <system_error>
#include <thread>

#include "zero/sys/sys.hpp"

#if !MAYA_OS_WINDOWS
#include <cerrno>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#if MAYA_OS_LINUX
#include <linux/sockios.h>
#endif
#endif

namespace zero::sys {

namespace mp = maya::platform;

namespace {

std::string env(const char* k) {
    const char* v = std::getenv(k);
    return v && *v ? std::string(v) : std::string{};
}

/// The one-server-per-socket lock: held for the server's life.
std::optional<mp::native_file_lock>& server_lock() {
    static std::optional<mp::native_file_lock> l;
    return l;
}
int g_lock_fd = -1;  // a lock handed over across exec (POSIX)

}  // namespace

std::string join(const std::string& a, const std::string& b) { return mp::join_path(a, b); }
std::string home_dir() { return mp::home_dir(); }
std::string current_dir() { return mp::current_dir(); }
Pid current_pid() noexcept { return static_cast<Pid>(mp::current_pid()); }
std::string state_dir() { return join(mp::state_dir(), "zero"); }
std::string config_dir() { return join(mp::config_dir(), "zero"); }

// (std::filesystem::path takes a string as UTF-8 on Windows, in libstdc++)
std::optional<std::string> read_file(const std::string& path) {
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    if (!in) return std::nullopt;
    std::ostringstream s;
    s << in.rdbuf();
    return std::move(s).str();
}

bool rename_file(const std::string& from, const std::string& to) noexcept {
    std::error_code ec;
    std::filesystem::rename(std::filesystem::path(from), std::filesystem::path(to), ec);
    return !ec;
}

bool remove_file(const std::string& path) noexcept {
    std::error_code ec;
    return std::filesystem::remove(std::filesystem::path(path), ec);
}

bool write_private(const std::string& path, const std::string& bytes) noexcept {
#if MAYA_OS_WINDOWS
    return mp::write_file_atomic(path, bytes).has_value();
#else
    // Beside it, then renamed over it -- and on disk first: a rename the
    // disk has, of a file it hasn't, is an empty file after a power cut
    // (and what was there before is gone).
    for (std::size_t i = 1; i < path.size(); ++i)
        if (path[i] == '/') ::mkdir(path.substr(0, i).c_str(), 0700);
    const std::string tmp = path + "." + std::to_string(::getpid()) + ".tmp";  // (two terminals can save at once)
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return false;
    bool ok = true;
    for (std::size_t off = 0; ok && off < bytes.size();) {
        const ssize_t n = ::write(fd, bytes.data() + off, bytes.size() - off);
        if (n > 0) off += static_cast<std::size_t>(n);
        else if (n == 0 || errno != EINTR) ok = false;
    }
    if (ok && ::fsync(fd) != 0) ok = false;
    if (::close(fd) != 0) ok = false;  // (a full disk or a quota can say so only here)
    if (ok && ::rename(tmp.c_str(), path.c_str()) != 0) ok = false;
    if (!ok) {
        ::unlink(tmp.c_str());
        return false;
    }
    // ...and the name: its folder's entry
    const auto slash = path.rfind('/');
    const std::string dir = slash == path.npos ? std::string(".") : slash == 0 ? std::string("/") : path.substr(0, slash);
    if (const int d = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); d >= 0) {
        (void)::fsync(d);
        ::close(d);
    }
    return true;
#endif
}

Result<std::string> socket_path() {
    if (auto s = env("ZERO_SOCKET"); !s.empty()) return s;
    const std::string dir = mp::runtime_dir("zero");
    if (auto ok = mp::ensure_private_dir(dir); !ok)
        return std::unexpected(dir + " is not private to you; refusing to use it (" + describe("", ok.error()) + ")");
#if !MAYA_OS_WINDOWS
    // The folder itself, not what a link there points at: in /tmp (no
    // XDG_RUNTIME_DIR) anyone can leave a link under our name, to a folder of
    // ours today and of theirs tomorrow -- and be the server we connect to.
    struct stat st{};
    if (::lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::getuid() || (st.st_mode & 077) != 0)
        return std::unexpected(dir + " is not a folder of your own; refusing to use it");
#endif
    return join(dir, "default.sock");
}

std::string log_path() {
    auto s = socket_path();
    return s ? *s + ".log" : std::string{};
}

std::string self_exe() {
    std::string p = mp::current_exe();
    return p.empty() ? std::string("zero") : p;
}

void bigger_buffers(Stream& s) noexcept { s.set_buffers(1 << 20); }

std::size_t unread([[maybe_unused]] const Stream& s) noexcept {
#if MAYA_OS_LINUX
    int n = 0;
    if (::ioctl(s.handle().get(), SIOCOUTQ, &n) == 0 && n > 0) return static_cast<std::size_t>(n);
#elif defined(SO_NWRITE)
    int n = 0;
    socklen_t len = sizeof n;
    if (::getsockopt(s.handle().get(), SOL_SOCKET, SO_NWRITE, &n, &len) == 0 && n > 0) return static_cast<std::size_t>(n);
#endif
    return 0;
}

int server_lock_fd() noexcept { return g_lock_fd; }
void adopt_server_lock(int fd) noexcept { g_lock_fd = fd; }
void release_server_lock() noexcept {
    server_lock().reset();
    if (g_lock_fd >= 0) {
        (void)mp::owned_handle{native_of(g_lock_fd)};  // (closed: the lock goes with it)
        g_lock_fd = -1;
    }
}

void drop_inherited() noexcept {
#if !MAYA_OS_WINDOWS
    g_lock_fd = -1;
    long most = ::sysconf(_SC_OPEN_MAX);
    if (most < 0 || most > 65536) most = 65536;
    for (int fd = 3; fd < most; ++fd) ::close(fd);
#endif
}

bool take_server_lock(const std::string& path) {
    if (g_lock_fd >= 0 || server_lock()) return true;
    auto l = mp::native_file_lock::try_acquire(path);
    if (!l || !l->has_value()) return false;
    server_lock() = std::move(**l);
    return true;
}

Result<Stream> connect_at(const std::string& path) {
    auto s = Stream::connect(path);
    if (!s) return std::unexpected(describe("connect", s.error()));
    bigger_buffers(*s);
    return std::move(*s);
}

Result<Listener> listen_at(const std::string& path) {
    if (path.size() > mp::max_socket_path()) return std::unexpected("socket path too long: " + path);
    // One server per socket, ever. Two can start at once (two terminals
    // reconnecting after a crash, each starting one): without this, both
    // find no one answering, the second removes the first's fresh socket, and
    // both bring back the same windows. Held for the server's life; a lock
    // handed over across exec counts as held.
    if (g_lock_fd < 0 && !server_lock()) {
        auto l = mp::native_file_lock::try_acquire(path);
        if (!l) return std::unexpected(describe("lock " + path, l.error()));
        if (!l->has_value()) return std::unexpected("a server is already starting on " + path);
        server_lock() = std::move(**l);
    }
    // A stale socket from a crashed server: only remove it if nobody answers.
    if (auto probe = mp::local_stream::connect(path); probe) return std::unexpected("a server is already listening on " + path);
    mp::remove_socket_path(path);
    auto l = Listener::listen(path);
    if (!l) return std::unexpected(describe("listen on " + path, l.error()));
#if !MAYA_OS_WINDOWS
    // Whoever may write to the socket may talk to the server -- and ask it to
    // start another program. The default folder is private to you; a socket
    // of your own choosing (ZERO_SOCKET) may sit anywhere, so it is closed to
    // everyone else itself.
    std::error_code ec;
    std::filesystem::permissions(path, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::replace, ec);
#endif
    return std::move(*l);
}

namespace {

/// Write the greeting and read the server's: ok when it's this version's;
/// "" error when it's another version's (it answered, it's zero). `gone`
/// (when given): the connection ended or said nothing -- a server on its way
/// out or in, or a busy one; not: something else answered.
std::expected<void, std::string> greet(Stream& s, int wait_ms = 3000, bool* gone = nullptr) {
    if (gone) *gone = true;
    const std::string hs = proto::greeting();
    if (!s.write_all(hs.data(), hs.size())) return std::unexpected(std::string("server closed the connection"));
    std::string got;
    char buf[16];
    while (got.size() < 16) {
        auto n = s.read_blocking(buf, 16 - got.size(), wait_ms);
        if (!n) return std::unexpected(std::string("server didn't answer"));
        if (*n == 0) return std::unexpected(std::string("server closed the connection"));
        got.append(buf, *n);
    }
    if (gone) *gone = false;
    if (got.compare(0, 8, std::string(proto::kMagic, 8)) != 0) return std::unexpected(std::string("not a zero server"));
    if (got != hs) return std::unexpected(std::string{});  // another version
    return {};
}

bool past(std::chrono::steady_clock::time_point t) { return std::chrono::steady_clock::now() >= t; }

}  // namespace

bool can_hand_over() noexcept { return mp::can_pass_handles(); }

int handle_number([[maybe_unused]] mp::borrowed_handle h) noexcept {
#if MAYA_OS_WINDOWS
    return -1;
#else
    return h.get();
#endif
}

mp::native_handle native_of([[maybe_unused]] int n) noexcept {
#if MAYA_OS_WINDOWS
    return nullptr;
#else
    return n;
#endif
}

Result<void> hand_over(const std::string& path) {
    // Ask (frozen: any version understands), then wait for this version to
    // answer on the same socket. POSIX: the server execs this binary,
    // keeping its shells. Windows: it saves every window and starts this
    // binary, which brings them back (each shell anew, in its folder, under
    // its screen). A server too old to know the request just drops the
    // connection: no answer in time. (Before any loop: plain waiting.)
    {
        auto s = connect_at(path);
        if (!s) return std::unexpected(std::string(kNotRunning));
        const std::string req = proto::handoff_request(self_exe());
        if (!s->write_all(req.data(), req.size())) return std::unexpected(std::string("server closed the connection"));
        // Hold the connection until the server has read it (it closes its
        // end): a socket closed with bytes unread can reset (Windows), and
        // the request would be lost with it.
        char drain[64];
        for (int i = 0; i < 50; ++i) {
            auto n = s->read_blocking(drain, sizeof drain, 100);
            if (!n || *n == 0) break;
        }
    }
    // By the clock, not by tries: a server waits for its terminals, checks
    // the new binary starts, sends what it owes, execs, and the new one
    // takes every window over -- seconds, on a busy machine; and while the
    // old one still answers, each try is over at once.
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(25);
    while (!past(until)) {
        if (auto s = connect_at(path)) {
            if (auto ok = greet(*s)) return {};
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return std::unexpected(std::string("it didn't restart as this zero (a zero from before upgrades kept windows can't)"));
}

Result<Stream> connect_or_spawn_server() {
    auto path = socket_path();
    if (!path) return std::unexpected(path.error());
    if (auto s = connect_at(*path)) return s;

    // No server: start one as a proper daemon (its own session, no terminal,
    // output to the log), and connect once it listens. It's up in a few ms;
    // waiting is by connecting, not a fixed sleep. (Before any loop: the
    // client has nothing else to do yet.)
    const std::string log = log_path();
    // (the server's own mask is a daemon's; its shells get the one this
    // terminal's shell has: sys::spawn_pty)
    std::vector<std::pair<std::string, std::string>> extra;
    if (const int um = current_umask(); um >= 0) {
        char oct[16];
        std::snprintf(oct, sizeof oct, "%03o", static_cast<unsigned>(um) & 0777u);
        extra.emplace_back("ZERO_UMASK", oct);
    }
    auto pid = mp::spawn_detached({self_exe(), "server"}, log, extra);
    if (!pid) return std::unexpected(describe("starting the server", pid.error()));
    for (int i = 0; i < 500; ++i) {  // up to ~5 s
        if (auto s = connect_at(*path)) return s;
        std::this_thread::sleep_for(std::chrono::milliseconds(i < 50 ? 2 : 10));
    }
    return std::unexpected("zero didn't start; what went wrong is in " + log);
}

Result<Stream> connect_server(bool quiet) {
    auto path = socket_path();
    if (!path) return std::unexpected(path.error());
    // A server that is there but slow to say so -- starting, taking its
    // windows over from the zero before it (another terminal asked), a
    // machine short of memory -- is waited for: its silence, or a connection
    // the zero before it closed on its way out, isn't "no server". Half a
    // minute of that, said once, before giving up.
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    bool said = false, handed = false;
    const auto wait = [&](const std::string& why) {
        if (past(until)) return false;
        // (not on a terminal handed over raw by the zero before this one: it shows the tab)
        if (!quiet && !said && is_terminal(2) && env("ZERO_TTY").empty()) {
            std::fprintf(stderr, "\x1b[2m[zero]\x1b[0m waiting for zero (%s)\xe2\x80\xa6\n", why.c_str());
            said = true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        return true;
    };
    int starts = 0;
    for (;;) {
        auto s = connect_or_spawn_server();
        if (!s) {  // (none came up in time: once more -- another terminal's may have been on its way in, or out)
            if (++starts < 2 && wait("it is starting")) continue;
            return s;
        }
        bool gone = false;
        auto ok = greet(*s, 3000, &gone);
        if (ok) return s;
        if (!ok.error().empty()) {
            if (gone && wait(ok.error())) continue;
            return std::unexpected(gone ? "zero is running but " + ok.error() + " (its log: " + log_path() + ")" : ok.error());
        }
        // another version is running: it hands its windows over to this one
        if (handed) return std::unexpected(std::string("the zero that has your windows is another version, and stayed so after handing them over"));
        handed = true;
        if (auto h = hand_over(*path); !h)
            return std::unexpected("the zero that has your windows didn't hand them over to this one (why is in " + log_path() +
                                   "; one from before upgrades kept windows can't). `zero kill-server` closes them (and the programs "
                                   "in them) so this one can start");
        // (this version answered there: now, to stay)
    }
}

}  // namespace zero::sys
