// The client's host: the terminal (raw stdin, stdout) and the server socket.

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <poll.h>
#include <map>
#include <memory>
#include <sys/wait.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <unistd.h>

#include <maya/terminal/replies.hpp>

#include "zero/client/client.hpp"
#include <toe/term/update.hpp>
#include "zero/sys/sys.hpp"
#include "zero/term/snapshot.hpp"

namespace zero::client {

namespace {

using Registration = maya::platform::native_reactor::registration;
constexpr std::uint64_t kSock = maya::shared_host<>::kFirstExtToken;
constexpr std::uint64_t kProbeBase = kSock + 16;  // and up: machines being asked for their windows

std::int64_t now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string handshake_bytes() {
    std::string h(proto::kMagic, sizeof proto::kMagic);
    const auto fp = wire::to_le(proto::kFingerprint);
    h.append(reinterpret_cast<const char*>(&fp), sizeof fp);
    return h;
}

void send_frame(int fd, const proto::ClientMsg& m) {
    std::string f;
    wire::append_frame(f, m);
    sys::write_all(fd, f.data(), f.size());
}

/// Blocking: read and verify the server's 16-byte greeting.
std::expected<void, std::string> expect_handshake(int fd) {
    std::string got;
    char buf[16];
    while (got.size() < 16) {
        const ssize_t n = ::read(fd, buf, 16 - got.size());
        if (n <= 0) return std::unexpected(std::string("server closed the connection"));
        got.append(buf, static_cast<std::size_t>(n));
    }
    if (got.compare(0, 8, std::string(proto::kMagic, 8)) != 0) return std::unexpected(std::string("not a zero server"));
    if (got != handshake_bytes())
        return std::unexpected(std::string("the running server is a different version of zero; "
                                           "run `zero kill-server` (its windows will close) or finish them first"));
    return {};
}

}  // namespace

std::string handle_path(const std::string& handle) {
    if (handle.empty() || handle.find('/') != handle.npos || handle.starts_with(".")) return {};
    std::string dir;
    if (const char* s = std::getenv("ZERO_SOCKET"); s && *s) dir = std::string(s) + ".handles";
    else if (const char* x = std::getenv("XDG_STATE_HOME"); x && *x) dir = std::string(x) + "/zero/handles";
    else if (const char* h = std::getenv("HOME"); h && *h) dir = std::string(h) + "/.local/state/zero/handles";
    else return {};
    return dir + "/" + handle;
}

/// zero's part of the client's host: its server connection, the machines it
/// asks about, and its own effects. The terminal -- raw mode, keys as typed,
/// resizes, every byte out, giving it back -- is maya's (maya::shared_host,
/// which this extends): zero -> maya -> jaal.
class Zero {
public:
    struct ProbeJob {
        std::string host;
        pid_t pid;
        Fd fd;
        Registration reg;
        std::string out;
        std::chrono::steady_clock::time_point started;
    };

    using events = std::variant<FromServer, ServerLost, RemoteList>;

    explicit Zero(Fd sock) : sock_{std::move(sock)} {}
    Zero(Zero&&) = default;

    template <class Cx>
    void attach(Cx& cx) {
        watch_ = [&cx](int fd, std::uint64_t token) -> std::optional<Registration> {
            auto r = cx.watch(fd, maya::platform::interest::read, token);
            if (!r) return std::nullopt;
            return std::optional<Registration>(std::move(*r));
        };
        emit_ = [&cx](RemoteList r) { cx.emit(std::move(r)); };
        sys::set_nonblocking(sock_.get());
        auto s = cx.watch(sock_.get(), maya::platform::interest::read, kSock);
        if (!s) { cx.stop(70); return; }
        sock_reg_.emplace(std::move(*s));
    }

    template <class Cx>
    void on_ready(Cx& cx, const maya::readiness& r) {
        if (!probes_.empty()) reap_late_probes();
        char* const buf = buf_.get();
        if (r.token >= kProbeBase) return probe_ready(r.token);
        if (r.token != kSock) return;
        for (;;) {
            const ssize_t n = ::read(sock_.get(), buf, kReadBuf);
            if (n == 0) { cx.emit(ServerLost{"connection closed"}); return; }
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) return;
                cx.emit(ServerLost{std::strerror(errno)});
                return;
            }
            frames_.feed(std::string_view(buf, static_cast<std::size_t>(n)));
            for (;;) {
                auto msg = frames_.next();
                if (!msg) { cx.emit(ServerLost{"corrupt data from server"}); return; }
                if (!*msg) break;
                cx.emit(FromServer{std::move(**msg), now_ms()});
                if (done_) return;
            }
        }
    }

    // ── asking other machines for their windows (zero ls --tsv over ssh) ──
    // In the background: a child with its own session (it can't touch this
    // terminal), stdin from /dev/null, batch mode (it can't prompt); its
    // output is read as it comes and reported when it ends.
    void handle(Probe p) {
        if (!watch_) return;
        for (const auto& [_, q] : probes_)
            if (q.host == p.host) return;  // already asking
        int fds[2];
        if (::pipe(fds) != 0) return;
        const auto argv_s = probe_argv(p.host);
        const pid_t pid = ::fork();
        if (pid < 0) {
            ::close(fds[0]);
            ::close(fds[1]);
            return;
        }
        if (pid == 0) {
            ::setsid();
            const int nul = ::open("/dev/null", O_RDWR);
            ::dup2(nul, 0);
            ::dup2(fds[1], 1);
            ::dup2(nul, 2);
            ::close(fds[0]);
            std::vector<char*> argv;
            for (const auto& a : argv_s) argv.push_back(const_cast<char*>(a.c_str()));
            argv.push_back(nullptr);
            ::execvp(argv[0], argv.data());
            ::_exit(127);
        }
        ::close(fds[1]);
        sys::set_nonblocking(fds[0]);
        const std::uint64_t token = kProbeBase + next_probe_++;
        auto reg = watch_(fds[0], token);
        if (!reg) {
            ::close(fds[0]);
            ::kill(pid, SIGKILL);
            ::waitpid(pid, nullptr, 0);
            return;
        }
        probes_.emplace(token, ProbeJob{p.host, pid, Fd{fds[0]}, std::move(*reg), {}, std::chrono::steady_clock::now()});
    }

    void probe_ready(std::uint64_t token) {
        auto it = probes_.find(token);
        if (it == probes_.end()) return;
        char* const buf = buf_.get();
        for (;;) {
            const ssize_t n = ::read(it->second.fd.get(), buf, kReadBuf);
            if (n > 0) {
                if (it->second.out.size() < (1u << 20)) it->second.out.append(buf, static_cast<std::size_t>(n));
                continue;
            }
            if (n < 0 && (errno == EINTR)) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
            break;  // EOF: it's done
        }
        finish_probe(it);
    }

    /// The asking is over (its output ended, or it took too long): reap it
    /// -- never blocking: a straggler is killed first -- and say what came.
    void finish_probe(std::map<std::uint64_t, ProbeJob>::iterator it, bool late = false) {
        int st = 0;
        if (late || ::waitpid(it->second.pid, &st, WNOHANG) == 0) {
            ::kill(-it->second.pid, SIGKILL);
            ::kill(it->second.pid, SIGKILL);
            ::waitpid(it->second.pid, &st, 0);
        }
        const bool ok = !late && WIFEXITED(st) && WEXITSTATUS(st) == 0;
        emit_(RemoteList{it->second.host, std::move(it->second.out), ok});
        probes_.erase(it);
    }

    /// Probes that outstayed 10 s: the machine counts as unreachable.
    void reap_late_probes() {
        const auto now = std::chrono::steady_clock::now();
        for (auto it = probes_.begin(); it != probes_.end();) {
            auto next = std::next(it);
            if (now - it->second.started > std::chrono::seconds(10)) finish_probe(it, true);
            it = next;
        }
    }
    void handle(Send s) { send_frame(sock_.get(), s.msg); }
    /// A link clicked in a tab: the desktop opens it (xdg-open / open), in a
    /// grandchild with its own session and no tty -- it can't touch this
    /// terminal or outlive anything zero waits for. ZERO_OPENER overrides.
    void handle(OpenUrl o) {
        if (o.url.empty() || o.url.size() > 4096 || o.url.find_first_of(std::string_view("\0\n\r", 3)) != std::string::npos) return;
        const char* env = std::getenv("ZERO_OPENER");
#ifdef __APPLE__
        const std::string opener = env && *env ? env : "open";
#else
        const std::string opener = env && *env ? env : "xdg-open";
#endif
        const pid_t pid = ::fork();
        if (pid < 0) return;
        if (pid == 0) {
            ::setsid();
            if (::fork() != 0) ::_exit(0);  // the grandchild runs it; init reaps it
            const int nul = ::open("/dev/null", O_RDWR);
            ::dup2(nul, 0);
            ::dup2(nul, 1);
            ::dup2(nul, 2);
            const char* argv[] = {opener.c_str(), o.url.c_str(), nullptr};
            ::execvp(argv[0], const_cast<char* const*>(argv));
            ::_exit(127);
        }
        ::waitpid(pid, nullptr, 0);  // (the child exits at once)
    }
    void handle(Remember r) {
        for (std::size_t i = 1; i < r.path.size(); ++i)
            if (r.path[i] == '/') ::mkdir(r.path.substr(0, i).c_str(), 0700);
        const std::string tmp = r.path + ".tmp";
        if (FILE* f = std::fopen(tmp.c_str(), "w")) {
            std::fputs(r.text.c_str(), f);
            std::fclose(f);
            std::rename(tmp.c_str(), r.path.c_str());
        }
    }
    void handle(Farewell f) {
        farewell_ = std::move(f.text);
        if (!f.restore.empty()) restore_ = std::move(f.restore);
        exec_ = std::move(f.exec);
        done_ = true;
    }

    /// What zero says last, before maya gives the terminal back (every mode
    /// reset, reports swallowed, cooked mode): drop zero's scroll region,
    /// clear the bar row, and leave the cursor where the shell's prompt goes
    /// (right under the content when the program said where that is; else
    /// the last row). Every way out comes here: detach, server gone, a signal.
    std::string goodbye() {
        for (auto& [_, q] : probes_) {  // still asking somewhere: stop
            ::kill(-q.pid, SIGKILL);
            ::kill(q.pid, SIGKILL);
            ::waitpid(q.pid, nullptr, 0);
        }
        probes_.clear();
        const proto::Size sz = sys::tty_size(1);
        std::string out = !restore_.empty() ? restore_
                                            : "\x1b[?2026l\x1b[r\x1b[" + std::to_string(sz.rows) + ";1H\x1b[0m\x1b[2K";
        out += "\x1b]7777;zero;off\x1b\\";  // a zero outside (we were nested in its tab): we're gone
        return out;
    }
    /// The terminal is the shell's again: say why zero left, if it did.
    void after_release() {
        if (!farewell_.empty()) std::fprintf(stderr, "\x1b[2m[zero]\x1b[0m %s\r\n", farewell_.c_str());
    }

private:
    Fd sock_;
    // Read scratch, allocated once and never zero-filled. As a local array,
    // C++26 (erroneous behaviour) would memset all 64 KiB on every wake --
    // the largest cost of a keystroke's echo.
    static constexpr std::size_t kReadBuf = 64 * 1024;
    std::unique_ptr<char[]> buf_ = std::make_unique_for_overwrite<char[]>(kReadBuf);
    std::optional<Registration> sock_reg_;
    wire::FrameReader<proto::ServerMsg> frames_;
    std::string farewell_;
    std::string restore_;  // the program's own goodbye bytes, if it sent any
    std::map<std::uint64_t, ProbeJob> probes_;
    std::uint64_t next_probe_ = 0;
    std::function<std::optional<Registration>(int, std::uint64_t)> watch_;  // the loop's, once attached
    std::function<void(RemoteList)> emit_;
    std::vector<std::string> exec_;  // run this in the terminal next (going to another machine)

public:
    [[nodiscard]] const std::vector<std::string>& exec() const noexcept { return exec_; }

private:
    bool done_ = false;
};

namespace {
}  // namespace

int attach(const AttachOptions& opt) {
    if (!::isatty(0) || !::isatty(1)) {
        std::fprintf(stderr, "zero: attach needs a terminal (stdin and stdout must be a tty)\n");
        return 1;
    }
    if (const char* inside = std::getenv("ZERO_WINDOW"); inside && *inside && !std::getenv("ZERO_NESTED")) {
        // zero inside zero on the same machine: a second bar, a second
        // prefix fighting the first -- never what you want. Point at what is.
        std::fprintf(stderr,
                     "\x1b[2m[zero]\x1b[0m you're in zero already (window %s): ⌃B s shows every window, ⌃B c opens a tab.\n"
                     "       (to really run zero inside zero, set ZERO_NESTED=1)\n",
                     inside);
        return 1;
    }
    auto sock = sys::connect_or_spawn_server();
    if (!sock) {
        std::fprintf(stderr, "zero: %s\n", sock.error().c_str());
        return 1;
    }
    {
        const std::string hs = handshake_bytes();
        sys::write_all(sock->get(), hs.data(), hs.size());
        if (auto ok = expect_handshake(sock->get()); !ok) {
            std::fprintf(stderr, "zero: %s\n", ok.error().c_str());
            return 1;
        }
    }

    // The terminal is maya's: raw, rescued on a crash, handed back clean.
    maya::SharedTty tty;
    if (!tty.open()) {
        std::fprintf(stderr, "zero: couldn't put the terminal in raw mode\n");
        return 1;
    }

    Client::Model model;
    model.settings = Settings::load();
    model.theme_shown = model.settings.theme();  // zero wears its theme from the first frame
    ui::use_palette(ui::palette_of(model.theme_shown));
    model.prefix_forced = opt.prefix != 0;  // --prefix / ZERO_PREFIX beat the setting
    model.prefix = opt.prefix ? opt.prefix : model.settings.prefix();
    // A resume token (zero ssh coming back after a drop): the window it last
    // showed wins -- you may have switched since you first connected.
    std::string window = opt.window;
    model.handle_path = handle_path(opt.handle);
    if (!model.handle_path.empty())
        if (FILE* f = std::fopen(model.handle_path.c_str(), "r")) {
            char buf[256];
            const std::size_t n = std::fread(buf, 1, sizeof buf, f);
            std::fclose(f);
            if (n > 0) window.assign(buf, n);
        }
    model.welcome = window.empty() && opt.command.empty();
    const auto tsz = tty.size();
    proto::Size full{static_cast<std::uint16_t>(tsz.cols), static_cast<std::uint16_t>(tsz.rows)};
    if (full.rows < 4) full.rows = 24;
    // Take the terminal -- inside the program: here zero only asks the
    // terminal its questions (where's the cursor, what can you do); the
    // answers arrive as input, and Client::update settles the window on them
    // (attach_settle). Nothing blocks before the loop runs.
    model.asking.on = true;
    model.asking.full = full;
    model.late_cpr_until = now_ms() + 5000;  // (answers that come later still aren't typing)
    {  // (the cursor last: when its answer is in, every answer is)
        namespace q = maya::replies;
        tty.write(std::string(q::ask_version) + q::ask_mode(2029) + q::ask_mode(1006) + std::string(q::ask_cursor));
    }

    proto::Hello& hello = model.asking.hello;
    hello.mode = proto::HelloMode::attach;
    hello.window = window;
    hello.create = opt.create;
    hello.history = opt.history ? opt.history : model.settings.fullscreen() ? 1 : 0;  // fullscreen: the screen, not history
    hello.command = opt.command.empty() ? model.settings.shell_command() : opt.command;
    if (char cwd[PATH_MAX]; ::getcwd(cwd, sizeof cwd)) hello.cwd = cwd;
    if (const char* t = std::getenv("TERM")) hello.term = t;
    if (const char* t = std::getenv("COLORTERM")) hello.colorterm = t;

    const std::string term = hello.term;
    model.notify_style = term == "xterm-kitty" ? "99" : term.starts_with("foot") ? "777" : "9";
    model.config_stamp = config_stamp();

    maya::shared_host<Zero> host{tty, Zero{std::move(*sock)}};
    maya::run_options ro;
    ro.default_signal_exit = true;
    // stderr is your terminal: nothing of zero's own may land on it (a slow
    // frame is worth knowing about, in the log you asked for, not your shell)
    ro.kernel.slow = [](std::string_view leaf, std::size_t, std::chrono::nanoseconds took) {
        if (const char* p = std::getenv("ZERO_SLOW_LOG"))
            if (FILE* f = std::fopen(p, "a")) {
                std::fprintf(f, "slow update: %.*s took %.1f ms\n", static_cast<int>(leaf.size()), leaf.data(),
                             std::chrono::duration<double, std::milli>(took).count());
                std::fclose(f);
            }
    };
    maya::durable<Client> d;
    d.resume = std::move(model);
    d.resume_cmd = Client::Cmd::after("probe-end", std::chrono::milliseconds(400), ProbeEnd{});  // a terminal that doesn't answer
    const int rc = maya::run_on<Client>(host, std::move(ro), std::move(d));
    if (!host.exec().empty()) {  // on to another machine, in this same terminal
        std::vector<char*> argv;
        for (const auto& a : host.exec()) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        ::execv(argv[0], argv.data());
        std::perror("zero: exec");
        return 1;
    }
    return rc;
}

}  // namespace zero::client
