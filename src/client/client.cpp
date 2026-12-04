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
#include <sys/wait.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <unistd.h>

#include "zero/client/client.hpp"
#include <toe/term/update.hpp>
#include "zero/sys/sys.hpp"
#include "zero/term/snapshot.hpp"

namespace zero::client {

namespace {

using Registration = jaal::platform::native_reactor::registration;
constexpr std::uint64_t kStdin = 1;
constexpr std::uint64_t kSock = 2;
constexpr std::uint64_t kProbeBase = 16;  // and up: machines being asked for their windows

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

class Host {
public:
    struct ProbeJob {
        std::string host;
        pid_t pid;
        Fd fd;
        Registration reg;
        std::string out;
        std::chrono::steady_clock::time_point started;
    };

    using event_type = std::variant<Stdin, FromServer, Winch, ServerLost, RemoteList>;
    using Cx = jaal::host_context<Host>;

    Host(Fd sock, sys::RawMode& raw) : sock_{std::move(sock)}, raw_{raw} {}

    void attach(Cx& cx) {
        cx_ = &cx;
        sys::set_nonblocking(sock_.get());
        auto a = cx.watch(0, jaal::interest::read, kStdin);
        auto b = cx.watch(sock_.get(), jaal::interest::read, kSock);
        if (!a || !b) { cx.stop(70); return; }
        stdin_reg_.emplace(std::move(*a));
        sock_reg_.emplace(std::move(*b));
    }

    void on_ready(Cx& cx, const jaal::readiness& r) {
        if (!probes_.empty()) reap_late_probes(cx);
        char buf[64 * 1024];
        if (r.token == kStdin) {
            const ssize_t n = ::read(0, buf, sizeof buf);
            if (n > 0) cx.emit(Stdin{std::string(buf, static_cast<std::size_t>(n)), now_ms()});
            else if (n == 0 || (errno != EINTR && errno != EAGAIN)) cx.stop(0);  // terminal gone
            return;
        }
        if (r.token >= kProbeBase) return probe_ready(cx, r.token);
        if (r.token != kSock) return;
        for (;;) {
            const ssize_t n = ::read(sock_.get(), buf, sizeof buf);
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

    void on_signal(Cx& cx, jaal::sig s) {
        if (s == jaal::sig::resize) cx.emit(Winch{sys::tty_size(1)});
    }

    void handle(WriteTty w) { sys::write_all(1, w.bytes.data(), w.bytes.size()); }

    // ── asking other machines for their windows (zero ls --tsv over ssh) ──
    // In the background: a child with its own session (it can't touch this
    // terminal), stdin from /dev/null, batch mode (it can't prompt); its
    // output is read as it comes and reported when it ends.
    void handle(Probe p) {
        if (!cx_) return;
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
        auto reg = cx_->watch(fds[0], jaal::interest::read, token);
        if (!reg) {
            ::close(fds[0]);
            ::kill(pid, SIGKILL);
            ::waitpid(pid, nullptr, 0);
            return;
        }
        probes_.emplace(token, ProbeJob{p.host, pid, Fd{fds[0]}, std::move(*reg), {}, std::chrono::steady_clock::now()});
    }

    void probe_ready(Cx& cx, std::uint64_t token) {
        auto it = probes_.find(token);
        if (it == probes_.end()) return;
        char buf[16384];
        for (;;) {
            const ssize_t n = ::read(it->second.fd.get(), buf, sizeof buf);
            if (n > 0) {
                if (it->second.out.size() < (1u << 20)) it->second.out.append(buf, static_cast<std::size_t>(n));
                continue;
            }
            if (n < 0 && (errno == EINTR)) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
            break;  // EOF: it's done
        }
        finish_probe(cx, it);
    }

    /// The asking is over (its output ended, or it took too long): reap it
    /// -- never blocking: a straggler is killed first -- and say what came.
    void finish_probe(Cx& cx, std::map<std::uint64_t, ProbeJob>::iterator it, bool late = false) {
        int st = 0;
        if (late || ::waitpid(it->second.pid, &st, WNOHANG) == 0) {
            ::kill(-it->second.pid, SIGKILL);
            ::kill(it->second.pid, SIGKILL);
            ::waitpid(it->second.pid, &st, 0);
        }
        const bool ok = !late && WIFEXITED(st) && WEXITSTATUS(st) == 0;
        cx.emit(RemoteList{it->second.host, std::move(it->second.out), ok});
        probes_.erase(it);
    }

    /// Probes that outstayed 10 s: the machine counts as unreachable.
    void reap_late_probes(Cx& cx) {
        const auto now = std::chrono::steady_clock::now();
        for (auto it = probes_.begin(); it != probes_.end();) {
            auto next = std::next(it);
            if (now - it->second.started > std::chrono::seconds(10)) finish_probe(cx, it, true);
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

    void release() {
        for (auto& [_, q] : probes_) {  // still asking somewhere: stop
            ::kill(-q.pid, SIGKILL);
            ::kill(q.pid, SIGKILL);
            ::waitpid(q.pid, nullptr, 0);
        }
        probes_.clear();
        // Give the terminal back on every path out (detach, server gone, a
        // signal): drop zero's scroll region, clear the bar row, and leave
        // the cursor where the shell's prompt goes (right under the content
        // when the program said where that is; else the last row).
        const proto::Size sz = sys::tty_size(1);
        std::string out = !restore_.empty() ? restore_
                                            : "\x1b[?2026l\x1b[r\x1b[" + std::to_string(sz.rows) + ";1H\x1b[0m\x1b[2K";
        out += term::reset_modes();
        out += "\x1b]7777;zero;off\x1b\\";  // a zero outside (we were nested in its tab): we're gone
        sys::write_all(1, out.data(), out.size());
        sys::drain_reports(0);  // mouse reports already on their way: not the shell's
        raw_.restore();
        if (!farewell_.empty()) std::fprintf(stderr, "\x1b[2m[zero]\x1b[0m %s\r\n", farewell_.c_str());
    }

private:
    Fd sock_;
    sys::RawMode& raw_;
    std::optional<Registration> stdin_reg_, sock_reg_;
    wire::FrameReader<proto::ServerMsg> frames_;
    std::string farewell_;
    std::string restore_;  // the program's own goodbye bytes, if it sent any
    std::map<std::uint64_t, ProbeJob> probes_;
    std::uint64_t next_probe_ = 0;
    Cx* cx_ = nullptr;
    std::vector<std::string> exec_;  // run this in the terminal next (going to another machine)

public:
    [[nodiscard]] const std::vector<std::string>& exec() const noexcept { return exec_; }

private:
    bool done_ = false;
};

namespace {
/// Where the shell left the cursor: CPR from the terminal, waited for
/// briefly (0-based row; the last row if the terminal doesn't answer).
/// Ask the terminal where the cursor is. Anything else that arrives meanwhile
/// (you typing as zero reconnects) goes to `typed`, not into the void.
bool got_cpr = false;  // the terminal answered the cursor query in time

/// What the terminal said about itself while zero asked where the cursor is.
struct TermCaps {
    std::string version;  // XTVERSION ("kitty(0.36)", "WezTerm 2024", ...)
    int passive = 0;      // DECRQM ?2029 (passive mouse tracking): 1/2 supported, 0 not
    int sgr = -1;         // DECRQM ?1006 (SGR mouse): 0 not supported, -1 didn't say
};

int cursor_row(proto::Size size, std::string& typed, TermCaps* caps = nullptr) {
    got_cpr = false;
    // XTVERSION and DECRQM first (what terminal is this, and which mouse
    // protocols does it have? -- over ssh too), the cursor report, which
    // every terminal sends, after: replies come in order, so by the time it's
    // here every answer that's coming is too. A terminal that knows none of
    // the questions just answers the last.
    const std::string ask = caps ? "\x1b[>0q\x1b[?2029$p\x1b[?1006$p\x1b[6n" : "\x1b[6n";
    sys::write_all(1, ask.data(), ask.size());
    std::string got;
    const auto take_replies = [&] {
        if (!caps) return;
        if (const auto v = got.find("\x1bP>|"); v != got.npos)
            if (const auto e = got.find("\x1b\\", v); e != got.npos) {
                caps->version = got.substr(v + 4, e - v - 4);
                got.erase(v, e + 2 - v);
            }
        for (std::size_t at; (at = got.find("\x1b[?")) != got.npos;) {  // DECRPM: ESC [ ? mode ; value $ y
            const auto e = got.find("$y", at);
            if (e == got.npos) break;
            int mode = 0, value = 0;
            const char* p = got.data() + at + 3;
            auto r = std::from_chars(p, got.data() + e, mode);
            if (r.ec == std::errc{} && r.ptr < got.data() + e && *r.ptr == ';') std::from_chars(r.ptr + 1, got.data() + e, value);
            if (mode == 2029) caps->passive = value == 1 || value == 2 ? value : 0;
            if (mode == 1006) caps->sgr = value;
            got.erase(at, e + 2 - at);
        }
    };
    for (int i = 0; i < 20; ++i) {  // up to ~400 ms
        pollfd p{0, POLLIN, 0};
        if (::poll(&p, 1, 20) > 0) {
            char buf[256];
            const ssize_t n = ::read(0, buf, sizeof buf);
            if (n > 0) got.append(buf, static_cast<std::size_t>(n));
        }
        take_replies();
        // the cursor report: ESC [ digits ; digits R (nothing else of this shape is pending)
        for (std::size_t r = got.find("\x1b["); r != got.npos; r = got.find("\x1b[", r + 1)) {
            std::size_t j = r + 2;
            while (j < got.size() && ((got[j] >= '0' && got[j] <= '9') || got[j] == ';')) ++j;
            if (j == r + 2 || j >= got.size() || got[j] != 'R') continue;
            int row = 0;
            std::from_chars(got.data() + r + 2, got.data() + j, row);
            typed = got.substr(0, r) + got.substr(j + 1);
            got_cpr = true;
            return std::clamp(row - 1, 0, size.rows - 1);
        }
    }
    typed = got;
    return size.rows - 1;
}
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

    sys::RawMode raw{0};
    if (!raw.active()) {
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
    proto::Size full = sys::tty_size(1);
    if (full.rows < 4) full.rows = 24;
    {
        // Take the terminal: the last row becomes zero's bar, the program
        // gets the rows above it.
        std::string typed;
        TermCaps caps;
        const bool fs = model.settings.fullscreen();
        std::string setup = model.outer.attach(full, cursor_row(full, typed, &caps), fs);
        const std::string& version = caps.version;
        // The mouse, as this terminal can do it best (docs/inline-mouse.md):
        // passive tracking where it exists (clicks to zero, the wheel and
        // selection stay the terminal's); the classic encoding where SGR
        // doesn't (the Linux console); SGR everywhere else.
        const char* term_env = std::getenv("TERM");
        const bool console = term_env && (std::string_view(term_env) == "linux" || std::string_view(term_env).starts_with("linux-"));
        model.outer.set_mouse_protocol(caps.passive != 0 && !std::getenv("ZERO_NO_PASSIVE_MOUSE"), console || caps.sgr == 0);
        // inline: the rows above the cursor are the terminal's (your prompt,
        // what ran before). zero leaves them be; output pushes them up.
        if (!fs) model.outer.set_foreign(model.outer.screen().cursor().row.get());
        model.term_name = version.substr(0, version.find_first_of(" ("));
        setup += "\x1b]7777;zero;on\x1b\\";  // a zero outside us (we're in one of its tabs, over ssh): steps aside
        model.key_rest = typed;  // typed while we connected: it goes first
        if (!fs && !got_cpr) model.late_cpr_until = now_ms() + 5000;  // the reply may yet come: it isn't typing
        model.outer.set_pinned(model.settings.pinned());
        if (model.settings.mouse()) setup += model.outer.set_capture(true);  // the bar is clickable from the start (auto: decided as the first bar draws)
        sys::write_all(1, setup.data(), setup.size());
    }

    proto::Hello hello;
    hello.mode = proto::HelloMode::attach;
    hello.size = model.outer.program_size();
    hello.window = window;
    hello.create = opt.create;
    hello.history = opt.history ? opt.history : model.settings.fullscreen() ? 1 : 0;  // fullscreen: the screen, not history
    hello.cursor_row = model.settings.fullscreen() ? -1 : model.outer.screen().cursor().row.get();
    hello.command = opt.command.empty() ? model.settings.shell_command() : opt.command;
    if (char cwd[PATH_MAX]; ::getcwd(cwd, sizeof cwd)) hello.cwd = cwd;
    if (const char* t = std::getenv("TERM")) hello.term = t;
    if (const char* t = std::getenv("COLORTERM")) hello.colorterm = t;
    send_frame(sock->get(), hello);
    send_frame(sock->get(), proto::List{});

    const std::string term = hello.term;
    model.notify_style = term == "xterm-kitty" ? "99" : term.starts_with("foot") ? "777" : "9";
    // Which terminal: what the environment says (it names the terminal around
    // us -- over ssh, TERM and LC_TERMINAL travel), else what it said (XTVERSION).
    {
        const char* tp = std::getenv("TERM_PROGRAM");
        std::string env_name;
        if (term == "xterm-kitty" || std::getenv("KITTY_WINDOW_ID")) env_name = "kitty";
        else if (std::getenv("WEZTERM_PANE") || (tp && std::string_view(tp) == "WezTerm")) env_name = "WezTerm";
        else if (tp && *tp && std::string_view(tp) != "tmux" && std::string_view(tp) != "zero") env_name = tp;
        else if (term.starts_with("foot")) env_name = "foot";
        else if (std::getenv("VTE_VERSION")) env_name = "VTE";
        if (!env_name.empty()) model.term_name = env_name;
        if (model.term_name == "xterm-kitty" || model.term_name.starts_with("kitty")) model.term_name = "kitty";
        if (model.term_name.starts_with("WezTerm") || model.term_name.starts_with("wezterm")) model.term_name = "WezTerm";
    }
    // kitty and WezTerm scroll their own view for us when set up: ask once (Attached sends it)
    if (model.term_name == "kitty") model.native = Client::Model::Native::kitty;
    if (model.term_name == "WezTerm") model.native = Client::Model::Native::wezterm;
    if (model.native != Client::Model::Native::none) model.kitty = Client::Model::KittyRc::asking;
    model.config_stamp = config_stamp();

    Host host{std::move(*sock), raw};
    jaal::run_options ro;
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
    jaal::durable<Client> d;
    d.resume = std::move(model);
    const int rc = jaal::run<Client>(host, std::move(ro), std::move(d));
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
