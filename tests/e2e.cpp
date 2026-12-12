// End-to-end: real zero binary, real ptys, an emulated OUTER terminal.
//
// Each "Term" runs `zero …` on a pty and folds everything zero writes into a
// toe terminal model: that model IS the user's terminal emulator. So we can
// assert what a user would see, including what landed in the terminal's own
// scrollback, which is the whole point of zero.
//
// Isolated: its own socket in a temp dir, /bin/sh with a fixed prompt. Never
// touches the user's windows. Every wait is bounded.

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <poll.h>
#include <string>
#include <thread>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <libproc.h>     // proc_listallpids
#include <sys/sysctl.h>  // KERN_PROCARGS2: a process's argv and environment
#include <util.h>        // forkpty
#else
#include <pty.h>         // forkpty
#endif

#include <toe/term/paint.hpp>
#include <toe/term/update.hpp>

#include "zero/sys/sys.hpp"
#include "zero/term/snapshot.hpp"

using namespace std::chrono;
using namespace zero;

namespace {

// (the suite drives ptys itself, POSIX: its own small owner and writer)
class Fd {
public:
    Fd() = default;
    explicit Fd(int fd) noexcept : fd_{fd} {}
    Fd(Fd&& o) noexcept : fd_{std::exchange(o.fd_, -1)} {}
    Fd& operator=(Fd&& o) noexcept {
        if (this != &o) reset(std::exchange(o.fd_, -1));
        return *this;
    }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() { reset(); }
    [[nodiscard]] int get() const noexcept { return fd_; }
    [[nodiscard]] explicit operator bool() const noexcept { return fd_ >= 0; }
    void reset(int fd = -1) noexcept {
        if (fd_ >= 0 && fd_ != fd) ::close(fd_);
        fd_ = fd;
    }
private:
    int fd_ = -1;
};

void write_all(int fd, const char* p, std::size_t n) {
    while (n > 0) {
        const ssize_t w = ::write(fd, p, n);
        if (w > 0) { p += w; n -= static_cast<std::size_t>(w); continue; }
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            pollfd pf{fd, POLLOUT, 0};
            if (::poll(&pf, 1, 5000) <= 0) return;
            continue;
        }
        return;
    }
}

int failures = 0;
std::string sock_dir;

#define EXPECT(cond, ...)                                                              \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            ++failures;                                                                \
            std::fprintf(stderr, "  \x1b[31mFAIL\x1b[0m %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::fprintf(stderr, "       " __VA_ARGS__);                               \
            std::fprintf(stderr, "\n");                                                \
        }                                                                              \
    } while (0)

std::vector<std::string> setenv_for_terms;  // extra environment for the next Terms

/// Write zero.vibe (the settings) as a user would: `text` is VIBE, "" = defaults.
void set_config(const std::string& text);
std::string read_config();

std::vector<std::string> base_env() {
    std::vector<std::string> extra = setenv_for_terms;
    std::vector<std::string> env = {"ZERO_SOCKET=" + sock_dir + "/sock", "SHELL=/bin/sh", "TERM=xterm-256color", "PS1=$ ",
            "ENV=", "HOME=" + sock_dir, "ZERO_WINDOW=", "ZERO_PREFIX=", "ZERO_OPENER=" + sock_dir + "/opener", "ZERO_NO_TOUR=1",
            "ZERO_COPIER=" + sock_dir + "/copier"};
    env.insert(env.end(), extra.begin(), extra.end());
    return env;
}

class Term {
public:
    Term(std::vector<std::string> argv, int cols = 100, int rows = 30)
        : model_{[] {
                     toe::term::Config c;
                     c.scrollback_lines = 20000;
                     return c;
                 }(),
                 toe::Extent{cols, rows}} {
        std::vector<std::string> args = std::move(argv);
        const std::vector<std::string> env = base_env();
        winsize ws{};
        ws.ws_col = static_cast<unsigned short>(cols);
        ws.ws_row = static_cast<unsigned short>(rows);
        std::vector<char*> cargv;
        for (auto& a : args) cargv.push_back(a.data());
        cargv.push_back(nullptr);
        int master = -1;
        const pid_t pid = ::forkpty(&master, nullptr, nullptr, &ws);
        if (pid < 0) {
            std::perror("forkpty");
            std::exit(2);
        }
        if (pid == 0) {
            for (const auto& kv : env) ::putenv(const_cast<char*>(kv.c_str()));
            ::execvp(cargv[0], cargv.data());
            ::_exit(127);
        }
        ::fcntl(master, F_SETFL, ::fcntl(master, F_GETFL) | O_NONBLOCK);
        ::fcntl(master, F_SETFD, FD_CLOEXEC);
        fd_ = Fd{master};
        pid_ = pid;
        live().push_back(this);
    }
    Term(const Term&) = delete;
    Term& operator=(const Term&) = delete;
    ~Term() {
        std::erase(live(), this);
        if (pid_ > 0) {
            ::kill(pid_, SIGKILL);
            // the pty first: on macOS a process can't finish exiting while its
            // terminal holds output nobody reads (a flood), so waiting with
            // the master open would wait forever
            fd_.reset();
            ::waitpid(pid_, nullptr, 0);
        }
    }

    void type(std::string_view s) { write_all(fd_.get(), s.data(), s.size()); }

    /// Pump output until `pred` holds or `ms` pass. Returns pred().
    template <class F>
    bool until(F&& pred, int ms = 5000) {
        const auto deadline = steady_clock::now() + milliseconds(ms);
        while (!pred()) {
            const auto left = duration_cast<milliseconds>(deadline - steady_clock::now()).count();
            if (left <= 0) return false;
            pump(static_cast<int>(left));
        }
        return true;
    }
    bool wait_text(std::string_view s, int ms = 5000) { return until([&] { return screen_has(s); }, ms); }

    /// Read whatever is there within `ms`. Like a real terminal, a frame begun
    /// with ?2026h is only "shown" once it ends: keep reading until it does.
    bool pump(int ms) {
        pump_others();
        if (!pump_once(ms)) return false;
        for (int i = 0; i < 200 && model_.screen.sync_active(); ++i)
            if (!pump_once(50)) break;
        return true;
    }
    bool pump_once(int ms) {
        // Wait on every open terminal at once: whichever has output is read
        // (into its own screen) at once -- this one's ends the wait.
        const auto until_t = steady_clock::now() + milliseconds(ms);
        for (;;) {
            std::vector<pollfd> ps;
            std::vector<Term*> who;
            for (Term* t : live())
                if (t == this || !t->exited_) {
                    ps.push_back({t->fd_.get(), POLLIN, 0});
                    who.push_back(t);
                }
            const auto left = std::max<long long>(0, duration_cast<milliseconds>(until_t - steady_clock::now()).count());
            if (::poll(ps.data(), ps.size(), static_cast<int>(left)) <= 0) return false;
            bool mine = false;
            for (std::size_t k = 0; k < ps.size(); ++k) {
                if (!(ps[k].revents & (POLLIN | POLLHUP | POLLERR))) continue;
                if (who[k] == this) mine = true;
                else who[k]->read_once();
            }
            if (mine) return read_once();
        }
    }
    bool read_once() {
        char buf[65536];
        const ssize_t n = ::read(fd_.get(), buf, sizeof buf);
        if (n <= 0) {
            exited_ = true;
            return false;
        }
        raw_.append(buf, static_cast<std::size_t>(n));
        kitty_seen();
        for (auto& c : toe::term::feed_output(model_, std::string_view(buf, static_cast<std::size_t>(n))))
            if (auto* w = std::get_if<toe::WriteChild>(&c)) {  // answer queries like a terminal
                if (steady_clock::now() < mute_until_) held_ += w->bytes;  // (a slow one: later)
                else type(w->bytes);
            }
        return true;
    }
    void drain(int ms = 150) {
        while (pump(ms)) {}
    }

    /// Every other open terminal reads what's there too, as a real terminal
    /// emulator always does. Waiting on one while another goes unread would
    /// stall that one's zero mid-write (a pty holds little -- on macOS, very
    /// little), and keys or the wheel typed there would never be acted on.
    static void pump_others_of(const Term* self) {
        for (Term* t : live())
            if (t != self && !t->exited_)
                for (int i = 0; i < 64; ++i) {
                    pollfd p{t->fd_.get(), POLLIN, 0};
                    if (::poll(&p, 1, 0) <= 0 || !t->read_once()) break;
                }
    }
    void pump_others() { pump_others_of(this); }

private:
    static std::vector<Term*>& live() {
        static std::vector<Term*> all;
        return all;
    }

public:

    std::string row(int r) const { return line(model_.screen.viewport_to_abs(r)); }
    std::string line(std::int64_t abs) const {
        std::string out;
        for (const auto& c : model_.screen.abs_row_cells(abs)) {
            if (c.spacer()) continue;
            toe::term::append_utf8(out, c.cp);
        }
        while (!out.empty() && out.back() == ' ') out.pop_back();
        return out;
    }
    bool screen_has(std::string_view s) const {
        for (int r = 0; r < model_.screen.size().rows; ++r)
            if (row(r).find(s) != std::string::npos) return true;
        return false;
    }
    /// Does the terminal's OWN history (above the screen) contain `s`?
    bool history_has(std::string_view s) const {
        const auto top = model_.screen.viewport_to_abs(0);
        for (std::int64_t a = 0; a < top; ++a)
            if (line(a).find(s) != std::string::npos) return true;
        return false;
    }
    int history_rows() const { return model_.screen.history_rows(); }
    std::int64_t model_top() const { return model_.screen.viewport_to_abs(0); }  // (line(a) for a < this is history)
    std::vector<toe::term::Cell> cells(int r) const {
        const auto row = model_.screen.row(toe::Row{r});
        return {row.begin(), row.end()};
    }
    int rows() const { return model_.screen.size().rows; }
    /// The bar's row (0-based): it floats right under the content, inline.
    int bar_row() const {
        for (int r = rows() - 1; r >= 0; --r)
            if (row(r).starts_with(" ⚡ ") || row(r).starts_with(" ⌃B ")) return r;
        return rows() - 1;
    }
    std::string bar() const { return row(bar_row()); }
    int find_row(std::string_view s) const {
        for (int r = 0; r < rows(); ++r)
            if (row(r).find(s) != std::string::npos) return r;
        return -1;
    }
    int count_rows(std::string_view s) const {
        int n = 0;
        for (int r = 0; r < rows(); ++r) n += row(r).find(s) != std::string::npos;
        return n;
    }
    std::string screen_text() const {
        std::string out;
        for (int r = 0; r < rows(); ++r) out += row(r) + "\n";
        return out;
    }
    int model_cursor_row() const { return model_.screen.cursor().row.get(); }
    std::uint32_t bg_at(int r, int c) const {
        const auto& cell = model_.screen.row(toe::Row{r})[static_cast<std::size_t>(c)];
        if (auto t = cell.pen.bg.as<toe::term::TrueColor>()) return (std::uint32_t{t->rgb.r} << 16) | (std::uint32_t{t->rgb.g} << 8) | t->rgb.b;
        return 0;
    }
    /// Foreground of the cell at (row, col), 0-based, as 0xRRGGBB (0 if not true colour).
    std::uint32_t fg_at(int r, int c) const {
        const auto& cell = model_.screen.row(toe::Row{r})[static_cast<std::size_t>(c)];
        if (auto t = cell.pen.fg.as<toe::term::TrueColor>()) return (std::uint32_t{t->rgb.r} << 16) | (std::uint32_t{t->rgb.g} << 8) | t->rgb.b;
        return 0;
    }
    /// Column (1-based) where `s` starts on screen row `r` (0-based), or 0.
    int column_of(int r, std::string_view s) const {
        int col = 0;
        for (const auto& c : model_.screen.row(toe::Row{r})) {
            if (c.spacer()) { ++col; continue; }
            std::string rest;
            int k = col;
            for (const auto& d : model_.screen.row(toe::Row{r}).subspan(static_cast<std::size_t>(col))) {
                if (!d.spacer()) toe::term::append_utf8(rest, d.cp);
                if (++k - col > 80) break;
            }
            if (rest.starts_with(s)) return col + 1;
            ++col;
        }
        return 0;
    }
    /// A left click at (col, row), 1-based, as SGR mouse bytes.
    void click(int col, int row1) {
        type("\x1b[<0;" + std::to_string(col) + ";" + std::to_string(row1) + "M");
        type("\x1b[<0;" + std::to_string(col) + ";" + std::to_string(row1) + "m");
    }
    bool mouse_on() const { return model_.screen.mouse_mode() != toe::term::Screen::MouseMode::off; }
    bool mouse_sgr() const { return model_.screen.mouse_sgr(); }
    const std::string& raw() const { return raw_; }
    void clear_raw() {
        raw_.clear();
        kitty_at_ = 0;
    }
    bool on_alt() const { return model_.screen.on_alt_screen(); }
    /// Play Contour: passive mouse tracking (DECSET 2029) is known; set
    /// before zero asks (right after the Term is made).
    void be_contour() { model_.screen.set_passive_mouse_capable(true); }
    bool mouse_passive() const { return model_.screen.passive_mouse(); }
    /// A click in the classic encoding (a terminal without SGR).
    void click_classic(int x, int y) {
        type(std::string("\x1b[M") + static_cast<char>(32 + 0) + static_cast<char>(32 + x) + static_cast<char>(32 + y));
        type(std::string("\x1b[M") + static_cast<char>(32 + 3) + static_cast<char>(32 + x) + static_cast<char>(32 + y));
    }
    /// What the terminal's keys send: kitty keyboard flags, modifyOtherKeys,
    /// and the kitty levels pushed on the screen it shows.
    int kitty_flags() const { return model_.screen.kitty_keyboard_flags(); }
    std::size_t images() const { return model_.screen.graphics().placements().size(); }
    int modify_other_keys() const { return model_.screen.modify_other_keys(); }
    std::size_t kitty_depth() const { return model_.screen.kitty_keyboard_stack(on_alt()).size() - 1; }
    /// The window was resized: the terminal reflows, the program gets SIGWINCH.
    void resize(int cols, int rows) {
        toe::term::resize(model_, toe::Extent{cols, rows});
        winsize ws{};
        ws.ws_col = static_cast<unsigned short>(cols);
        ws.ws_row = static_cast<unsigned short>(rows);
        ::ioctl(fd_.get(), TIOCSWINSZ, &ws);
    }
    bool exited() const { return exited_; }
    pid_t pid() const { return pid_; }
    void dump() const {
        if (const char* p = std::getenv("ZERO_E2E_RAW")) {
            static int n = 0;
            if (FILE* f = std::fopen((std::string(p) + std::to_string(n++)).c_str(), "w")) {
                std::fwrite(raw_.data(), 1, raw_.size(), f);
                std::fclose(f);
            }
        }
        std::fprintf(stderr, "    ┌ screen (%s, history %d)\n", on_alt() ? "alt" : "primary", history_rows());
        for (int r = 0; r < model_.screen.size().rows; ++r) std::fprintf(stderr, "    │%s\n", row(r).c_str());
    }

public:
    /// Play kitty: answer remote-control commands (`allow`: as kitty.conf
    /// permits scroll-window, or as it refuses) and keep its scroll position.
    void be_kitty(bool allow) {
        kitty_ = true;
        kitty_allow_ = allow;
    }
    int kitty_up() const { return kitty_up_; }   // rows its view is scrolled up
    int kitty_cmds() const { return kitty_n_; }  // commands seen
    /// Play WezTerm, with zero's lines in wezterm.lua (`installed`) or not:
    /// SetUserVar zero_scroll scrolls its view; "?" is answered only when installed.
    void be_wezterm(bool installed) {
        wez_ = true;
        kitty_allow_ = installed;
    }

private:
    bool kitty_ = false, kitty_allow_ = false, wez_ = false;
    int kitty_up_ = 0, kitty_n_ = 0;
    std::size_t kitty_at_ = 0;
    static std::string unbase64(std::string_view in) {
        std::string out;
        int val = 0, bits = -8;
        for (char ch : in) {
            const char* tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            const char* p = std::strchr(tbl, ch);
            if (!p || !ch) break;
            val = (val << 6) + static_cast<int>(p - tbl);
            bits += 6;
            if (bits >= 0) {
                out += static_cast<char>((val >> bits) & 0xff);
                bits -= 8;
            }
        }
        return out;
    }
    void kitty_seen() {
        if (wez_) {
            static constexpr std::string_view head = "\x1b]1337;SetUserVar=zero_scroll=";
            for (;;) {
                const auto at = raw_.find(head, kitty_at_);
                if (at == std::string::npos) return;
                const auto end = raw_.find('\a', at);
                if (end == std::string::npos) return;
                kitty_at_ = end + 1;
                ++kitty_n_;
                if (!kitty_allow_) continue;  // no lines in wezterm.lua: the var changes, nothing acts on it
                const std::string v = unbase64(std::string_view(raw_).substr(at + head.size(), end - at - head.size()));
                const std::string what = v.substr(0, v.find(' '));
                if (what == "?") type("\x1bP@zero-scroll ok\x1b\\");
                else if (what == "end") kitty_up_ = 0;
                else kitty_up_ = std::max(0, kitty_up_ - std::atoi(what.c_str()));
            }
        }
        if (!kitty_) return;
        for (;;) {
            const auto at = raw_.find("\x1bP@kitty-cmd", kitty_at_);
            if (at == std::string::npos) return;
            const auto end = raw_.find("\x1b\\", at);
            if (end == std::string::npos) return;
            kitty_at_ = end + 2;
            const std::string body = raw_.substr(at, end - at);
            ++kitty_n_;
            if (kitty_allow_) {
                if (body.find("\"end\"") != std::string::npos) {
                    kitty_up_ = 0;
                } else if (const auto a = body.find("\"amount\":["); a != std::string::npos) {
                    kitty_up_ = std::max(0, kitty_up_ - std::atoi(body.c_str() + a + 10));
                }
            }
            if (body.find("no_response") == std::string::npos)
                type(kitty_allow_ ? "\x1bP@kitty-cmd{\"ok\": true}\x1b\\" : "\x1bP@kitty-cmd{\"ok\": false, \"error\": \"Remote control is disabled\"}\x1b\\");
        }
    }

private:
    toe::term::Model model_;
    Fd fd_;
    pid_t pid_ = -1;
    std::string raw_;
    bool exited_ = false;
    steady_clock::time_point mute_until_{};
    std::string held_;

public:
    /// A slow terminal: replies to queries are held for `ms`, then sent with send_held().
    void mute_replies(int ms) { mute_until_ = steady_clock::now() + milliseconds(ms); }
    void send_held() { type(std::exchange(held_, {})); }
};

constexpr char kPrefix[] = "\x02";

std::string zero_bin() { return ZERO_BIN; }

/// A stand-in ssh for `zero ssh`: skips options, "connects" to any host by
/// running the command here. While `$sock_dir/net-down` exists it can't
/// reach anything (exit 255, as ssh does). The session's pid goes to
/// `$sock_dir/ssh.pid`, so a test can drop the connection.
std::string fake_ssh() {
    const std::string path = sock_dir + "/ssh";
    if (FILE* f = std::fopen(path.c_str(), "w")) {
        std::fprintf(f,
                     "#!/bin/sh\n"
                     "while [ $# -gt 0 ]; do case \"$1\" in -t|-o*) shift;; *) break;; esac; done\n"
                     "shift  # the host\n"
                     "[ -e '%s/net-down' ] && exit 255\n"
                     "echo $$ > '%s/ssh.pid'\n"
                     "exec sh -c \"$*\"\n",
                     sock_dir.c_str(), sock_dir.c_str());
        std::fclose(f);
    }
    ::chmod(path.c_str(), 0755);
    return path;
}

/// Drop the network: the "ssh" session dies as ssh does when the link is
/// gone (status 255, the remote zero client with it), and stays down.
void network_down() {
    if (FILE* f = std::fopen((sock_dir + "/net-down").c_str(), "w")) std::fclose(f);
    int pid = 0;
    if (FILE* f = std::fopen((sock_dir + "/ssh.pid").c_str(), "r")) {
        if (std::fscanf(f, "%d", &pid) != 1) pid = 0;
        std::fclose(f);
    }
    if (pid > 0) ::kill(pid, SIGKILL);  // exec'd into the remote zero: the session is gone
}
void network_up() { std::filesystem::remove(sock_dir + "/net-down"); }

/// SIGKILL the test's zero server (found by its ZERO_SOCKET), as a crash or
/// a power cut would: no goodbye, no last save.
/// Every process's pid, its command line and its environment (each
/// NUL-separated): /proc on Linux, the kernel's process arguments on macOS.
struct Proc {
    int pid;
    std::string cmd, env;
};
std::vector<Proc> processes() {
    std::vector<Proc> out;
#if defined(__APPLE__)
    std::vector<pid_t> pids(static_cast<std::size_t>(::proc_listallpids(nullptr, 0)) + 64);
    const int n = ::proc_listallpids(pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));
    for (int i = 0; i < n; ++i) {
        // KERN_PROCARGS2: argc, the exec path, padding, argv, then the environment
        int mib[3] = {CTL_KERN, KERN_PROCARGS2, pids[static_cast<std::size_t>(i)]};
        std::size_t size = 0;
        if (::sysctl(mib, 3, nullptr, &size, nullptr, 0) != 0 || size < sizeof(int)) continue;
        std::string buf(size, '\0');
        if (::sysctl(mib, 3, buf.data(), &size, nullptr, 0) != 0) continue;
        buf.resize(size);
        int argc = 0;
        std::memcpy(&argc, buf.data(), sizeof argc);
        std::size_t p = buf.find('\0', sizeof argc);  // past the exec path
        if (p == std::string::npos) continue;
        while (p < buf.size() && buf[p] == '\0') ++p;
        Proc pr{pids[static_cast<std::size_t>(i)], {}, {}};
        for (int a = 0; a < argc && p < buf.size(); ++a) {
            const std::size_t e = std::min(buf.find('\0', p), buf.size());
            pr.cmd.append(buf, p, e - p).push_back('\0');
            p = e + 1;
        }
        while (p < buf.size()) {
            const std::size_t e = std::min(buf.find('\0', p), buf.size());
            if (e == p) break;
            pr.env.append(buf, p, e - p).push_back('\0');
            p = e + 1;
        }
        out.push_back(std::move(pr));
    }
#else
    for (const auto& e : std::filesystem::directory_iterator("/proc")) {
        const std::string pid = e.path().filename();
        if (pid.empty() || pid.find_first_not_of("0123456789") != std::string::npos) continue;
        Proc pr{std::stoi(pid), {}, {}};
        if (FILE* f = std::fopen(("/proc/" + pid + "/cmdline").c_str(), "r")) {
            char buf[512];
            pr.cmd.assign(buf, std::fread(buf, 1, sizeof buf, f));
            std::fclose(f);
        }
        if (FILE* f = std::fopen(("/proc/" + pid + "/environ").c_str(), "r")) {
            std::string buf(65536, '\0');
            pr.env.assign(buf.data(), std::fread(buf.data(), 1, buf.size(), f));
            std::fclose(f);
        }
        out.push_back(std::move(pr));
    }
#endif
    return out;
}

bool kill_server_hard(bool everything = false) {
    const std::string want = "ZERO_SOCKET=" + sock_dir + "/sock";
    std::vector<pid_t> killed;
    for (const auto& p : processes()) {
        if (p.pid == ::getpid()) continue;
        if (!everything && (p.cmd.find("server") == std::string::npos || p.cmd.find("zero") == std::string::npos)) continue;
        if (p.env.find(want + '\0') == std::string::npos) continue;
        ::kill(p.pid, SIGKILL);
        killed.push_back(p.pid);
        if (std::getenv("ZERO_E2E_DEBUG")) {
            std::string c = p.cmd;
            std::ranges::replace(c, '\0', ' ');
            std::fprintf(stderr, "    (killed %d: %s)\n", p.pid, c.c_str());
        }
    }
    const bool found = !killed.empty();
    // gone for good before it returns (a dead pid's /proc entry lingers until
    // reaped: its cmdline empties) -- so the caller never kills the NEXT
    // server, started by the first `zero` after this
    for (int i = 0; i < 300 && !killed.empty(); ++i) {
        std::erase_if(killed, [](pid_t p) {
            if (::kill(p, 0) != 0) return true;
            std::FILE* f = std::fopen(("/proc/" + std::to_string(p) + "/cmdline").c_str(), "r");
            if (!f) return true;
            const int c = std::fgetc(f);
            std::fclose(f);
            return c == EOF;  // (a zombie: nothing left of it but its entry)
        });
        if (!killed.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    // ...and the socket answers nobody (a killed server's connections, queued
    // in the kernel, are refused only once it's really gone)
    for (int i = 0; found && i < 300; ++i) {
        const int s = ::socket(AF_UNIX, SOCK_STREAM, 0);
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        const std::string path = sock_dir + "/sock";
        std::memcpy(a.sun_path, path.c_str(), std::min(path.size() + 1, sizeof a.sun_path));
        const bool answers = ::connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0;
        ::close(s);
        if (!answers) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return found;
}

int run_zero(std::vector<std::string> args, std::string* out = nullptr) {
    Term t([&] {
        std::vector<std::string> a{zero_bin()};
        a.insert(a.end(), args.begin(), args.end());
        return a;
    }());
    t.until([&] { return t.exited(); }, 5000);
    if (out) {
        *out = "";
        for (int r = 0; r < 30; ++r) *out += t.row(r) + "\n";
    }
    return 0;
}

void set_config(const std::string& text) {
    std::filesystem::create_directories(sock_dir + "/.config/zero");
    const std::string p = sock_dir + "/.config/zero/zero.vibe";
    // the sections below click the bar any time (the default, Mouse = auto)
    const std::string body = text;
    if (FILE* f = std::fopen(p.c_str(), "w")) {
        std::fputs(body.c_str(), f);
        std::fclose(f);
    }
}

std::string read_config() {
    std::string conf;
    if (FILE* f = std::fopen((sock_dir + "/.config/zero/zero.vibe").c_str(), "r")) {
        char buf[16384];
        conf.assign(buf, std::fread(buf, 1, sizeof buf, f));
        std::fclose(f);
    }
    return conf;
}

// Each section has a time limit. Past it, the watchdog says which section
// hung and for how long, stops every process this run started (they all
// carry its ZERO_SOCKET), and fails the run -- never a silent hang.
std::mutex wd_mu;
const char* wd_section = "(start)";
steady_clock::time_point wd_since = steady_clock::now();
constexpr auto kSectionLimit = std::chrono::seconds(45);

void section(const char* name) {
    std::lock_guard lk(wd_mu);
    const auto now = steady_clock::now();
    const auto took = duration_cast<milliseconds>(now - wd_since).count();
    if (std::getenv("ZERO_E2E_TIMES")) std::printf("  (%lld ms)\n", static_cast<long long>(took));
    wd_section = name;
    wd_since = now;
    std::printf("\x1b[1m▸ %s\x1b[0m\n", name);
    std::fflush(stdout);
}

/// ZERO_E2E_ONLY=<text>: run only the sections whose name has it; `a|b`
/// runs those that have any of them (to reproduce what one leaves the next).
bool want(const char* name) {
    const char* only = std::getenv("ZERO_E2E_ONLY");
    if (!only || !*only) return true;
    const std::string_view n(name);
    for (std::string_view rest(only);;) {
        const auto bar = rest.find('|');
        if (const auto part = rest.substr(0, bar); !part.empty() && n.find(part) != std::string_view::npos) return true;
        if (bar == std::string_view::npos) return false;
        rest.remove_prefix(bar + 1);
    }
}

void start_watchdog() {
    std::thread([] {
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            std::lock_guard lk(wd_mu);
            if (steady_clock::now() - wd_since < kSectionLimit) continue;
            std::fprintf(stderr, "\x1b[31mHUNG\x1b[0m in section “%s” for %llds: stopping this run's processes\n", wd_section,
                         static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(kSectionLimit).count()));
            std::fflush(stderr);
            kill_server_hard(true);
            std::_Exit(3);
        }
    }).detach();
}

}  // namespace

int main() {
    // The terminal running the tests isn't the one zero runs in: its identity
    // (KITTY_WINDOW_ID, WEZTERM_PANE, TERM_PROGRAM, TMUX...) would leak into
    // every fake terminal -- a WezTerm test run from kitty took the kitty
    // path. Each section that wants one says so (setenv_for_terms).
    for (const char* v : {"KITTY_WINDOW_ID", "KITTY_PID", "KITTY_PUBLIC_KEY", "KITTY_LISTEN_ON", "KITTY_INSTALLATION_DIR",
                          "WEZTERM_PANE", "WEZTERM_UNIX_SOCKET", "WEZTERM_EXECUTABLE", "WT_SESSION", "ITERM_SESSION_ID",
                          "TERM_SESSION_ID", "ALACRITTY_WINDOW_ID", "TERM_PROGRAM", "TERM_PROGRAM_VERSION", "VTE_VERSION", "TMUX",
                          "TMUX_PANE", "ZELLIJ", "SSH_CONNECTION", "ZERO_WINDOW", "ZERO_NESTED", "ZERO_RESUME", "ZERO_TTY",
                          "ZERO_RECONNECTS", "TERMINFO", "COLORTERM"})
        ::unsetenv(v);
    char tmpl[] = "/tmp/zero-e2e-XXXXXX";
    sock_dir = ::mkdtemp(tmpl);
    // tabs run login shells, and macOS's /etc/profile sets its own PS1
    // ("host:dir user$ "): ~/.profile, read after it, puts "$ " back
    if (FILE* f = std::fopen((sock_dir + "/.profile").c_str(), "w")) {
        std::fputs("PS1='$ '\n", f);
        std::fclose(f);
    }
    if (FILE* f = std::fopen((sock_dir + "/copier").c_str(), "w")) {  // "copies": keeps it (never the real clipboard)
        std::fprintf(f, "#!/bin/sh\ncat > '%s/copied'\n", sock_dir.c_str());
        std::fclose(f);
        ::chmod((sock_dir + "/copier").c_str(), 0755);
    }
    if (FILE* f = std::fopen((sock_dir + "/opener").c_str(), "w")) {  // "opens" a link: notes it (never a real browser)
        std::fprintf(f, "#!/bin/sh\nprintf '%%s' \"$1\" > '%s/opened'\n", sock_dir.c_str());
        std::fclose(f);
        ::chmod((sock_dir + "/opener").c_str(), 0755);
    }
    std::signal(SIGPIPE, SIG_IGN);
    start_watchdog();
    const auto t_start = steady_clock::now();
    // ZERO_E2E_FROM=<text>: start at the first section whose name has it
    // (debugging one part without the half hour before it)
    const char* from = std::getenv("ZERO_E2E_FROM");
    const auto skip = [&](const char* name) {
        if (!from || !*from) return false;
        if (std::string_view(name).find(from) == std::string_view::npos) return true;
        from = nullptr;
        return false;
    };

    if (want("inline: what the terminal showed before zero stays -- on screen, then in its own scrollback; nothing is ever wiped")) {
        section("inline: what the terminal showed before zero stays -- on screen, then in its own scrollback; nothing is ever wiped");
        Term t({"/bin/sh", "-c", "for i in $(seq 1 60); do echo before$i; done; printf 'NEOFETCH-LIKE\\n'; exec " + std::string(zero_bin()) + " open keep"});
        EXPECT(t.until([&] { return t.screen_has("$"); }, 20000), "no prompt");  // (the very first start: a cold server, maybe a slow machine)
        if (!t.screen_has("$")) t.dump();
        t.drain(300);
        if (std::getenv("ZERO_E2E_DEBUG")) t.dump();
        EXPECT(t.screen_has("NEOFETCH-LIKE"), "zero cleared what was on screen before it");
        EXPECT(t.history_has("before1"), "zero wiped the terminal's scrollback (before1 gone, history %d)", t.history_rows());
        EXPECT(t.raw().find("\x1b[3J") == std::string::npos, "zero sent ED 3 (erase scrollback) inline");
        {  // the prompt sits right under it, the bar right under the prompt
            const int n = t.find_row("NEOFETCH-LIKE");
            EXPECT(n >= 0 && t.row(n + 1).find("$") != std::string::npos, "the shell didn't start right under what was there");
        }
        // output pushes it up into the terminal's own scrollback, kept
        t.type("for i in $(seq 1 40); do echo after$i; done\r");
        EXPECT(t.until([&] { return t.screen_has("after40"); }), "no output");
        t.drain(200);
        EXPECT(t.history_has("NEOFETCH-LIKE") && t.history_has("before1"), "what was there before zero didn't reach the terminal's scrollback");
        // a new tab and back: the scrollback grows, nothing is wiped
        const int h0 = t.history_rows();
        t.type(kPrefix);
        t.type("c");
        t.drain(400);
        t.type(kPrefix);
        t.type("l");
        EXPECT(t.until([&] { return t.screen_has("after40"); }), "switching back didn't show the tab");
        t.drain(200);
        EXPECT(t.history_has("before1") && t.history_rows() >= h0, "a tab switch wiped the terminal's scrollback (%d -> %d)", h0, t.history_rows());
        EXPECT(t.raw().find("\x1b[3J") == std::string::npos, "zero sent ED 3 (erase scrollback) inline");
        t.type(kPrefix);
        t.type("d");
        EXPECT(t.until([&] { return t.exited(); }), "detach should end it");
        run_zero({"close", "keep"});
    }

    if (want("inline: after `clear`, the menu dropping over what was there before zero leaves nothing behind")) {
        section("inline: after `clear`, the menu dropping over what was there before zero leaves nothing behind");
        Term t({"/bin/sh", "-c", "for i in $(seq 1 20); do echo before$i; done; exec " + std::string(zero_bin()) + " open cleared"});
        EXPECT(t.wait_text("$"), "no prompt");
        t.drain(300);
        t.type("clear\r");  // the prompt (and the bar under it) go to the top: rows zero once left be are the program's now
        EXPECT(t.until([&] { return t.bar_row() <= 3 && !t.screen_has("before20"); }), "clear didn't take the screen: bar on row %d", t.bar_row());
        t.drain(200);
        t.type(kPrefix);
        t.type("s");
        EXPECT(t.until([&] { return t.screen_has("this window"); }), "the menu didn't open");
        t.drain(200);
        t.type("\x1b");
        EXPECT(t.until([&] { return !t.screen_has("this window"); }, 3000), "the menu left itself behind on screen");
        t.drain(200);
        for (int r = t.bar_row() + 1; r < t.rows(); ++r)
            EXPECT(t.row(r).find_first_not_of(' ') == std::string::npos, "row %d under the bar kept the menu: '%s'", r, t.row(r).c_str());
        if (std::getenv("ZERO_E2E_DEBUG")) t.dump();
        t.type(kPrefix);
        t.type("d");
        EXPECT(t.until([&] { return t.exited(); }), "detach should end it");
        run_zero({"close", "cleared"});
    }

    if (want("out of the box, inline: the bar answers the mouse any time; the wheel is the terminal's own scrollback; the mouse always comes back")) {
        section("out of the box, inline: the bar answers the mouse any time; the wheel is the terminal's own scrollback; the mouse always comes back");
        std::remove((sock_dir + "/.config/zero/zero.vibe").c_str());  // no config at all
        Term o({zero_bin(), "open", "native"});
        EXPECT(o.wait_text("$"), "no prompt");
        o.type("for i in $(seq 1 80); do echo nat$i; done\r");
        EXPECT(o.until([&] { return o.screen_has("nat80"); }), "no output");
        o.drain(300);
        EXPECT(o.until([&] { return o.mouse_on() && o.mouse_sgr(); }), "idle, zero should hold the mouse: the bar must answer a click");
        // a click on the bar works, with nothing pressed first
        {
            const int br = o.bar_row(), c = o.column_of(br, "＋");
            EXPECT(c > 0, "no ＋ on the bar: '%s'", o.bar().c_str());
            o.click(c + 1, br + 1);
            EXPECT(o.until([&] { return o.bar().find("2 ") != std::string::npos; }), "a click on ＋ didn't open a tab: '%s'", o.bar().c_str());
            o.type("echo MENU-TAB-$((3*7))\r");
            EXPECT(o.until([&] { return o.screen_has("MENU-TAB-21"); }), "the new tab didn't type");
            o.type(kPrefix);
            o.type("p");
            EXPECT(o.until([&] { return o.screen_has("nat80"); }), "back to the first tab");
            o.drain(200);
        }
        // the wheel: the terminal's own scrollback, natively (the mouse is handed over)
        o.type("\x1b[<64;10;5M");
        EXPECT(o.until([&] { return !o.mouse_on(); }), "the wheel should hand the mouse to the terminal's own scrollback");
        EXPECT(!o.screen_has("lines up"), "the wheel should be the terminal's scrollback, not zero's view");
        // ...and it always comes back: a key
        o.type("x\x7f");
        EXPECT(o.until([&] { return o.mouse_on(); }), "typing should take the mouse back");
        // at the bottom, a wheel-down has nothing to scroll: zero keeps the mouse (the next click works)
        o.type("\x1b[<65;10;5M");
        o.drain(150);
        EXPECT(o.mouse_on(), "a wheel-down with the view at the bottom shouldn't hand the mouse over");
        // a click back into the window (focus)
        o.type("\x1b[<64;10;5M");
        EXPECT(o.until([&] { return !o.mouse_on(); }), "the wheel again");
        o.type("\x1b[O\x1b[I");
        EXPECT(o.until([&] { return o.mouse_on(); }), "focus coming back should take the mouse back");
        {  // a click cut in two: its press went to the terminal while lent, its release comes to zero
            const int br = o.bar_row(), c = o.column_of(br, "＋");
            o.type("\x1b[<0;" + std::to_string(c + 1) + ";" + std::to_string(br + 1) + "m");
            EXPECT(o.until([&] { return o.bar().find("3 ") != std::string::npos; }), "a click that straddled the hand-back was lost: '%s'", o.bar().c_str());
            o.type(kPrefix);
            o.type("x");
            o.until([&] { return o.bar().find("3 ") == std::string::npos; });
            o.type(kPrefix);
            o.type("1");
            o.drain(200);
        }
        // a pause in the scrolling
        o.type("\x1b[<64;10;5M");
        EXPECT(o.until([&] { return !o.mouse_on(); }), "the wheel once more");
        EXPECT(o.until([&] { return o.mouse_on(); }, 6000), "a pause in the scrolling should take the mouse back");
        // the menu: clicks work in it
        o.type(kPrefix);
        o.type("s");
        EXPECT(o.until([&] { return o.screen_has("windows") && o.mouse_on(); }), "the menu should hold the mouse (on=%d): %s", o.mouse_on(), o.screen_text().c_str());
        int row = -1;
        for (int r = 0; r < o.rows(); ++r) {
            const std::string line = o.row(r);
            if (line.find(" 2 ") != std::string::npos && line.find("› shell") != std::string::npos) { row = r; break; }
        }
        EXPECT(row >= 0, "the second tab row isn't in the map: %s", o.screen_text().c_str());
        if (row >= 0) o.click(o.column_of(row, "2 ") + 1, row + 1);
        EXPECT(o.until([&] { return o.screen_has("MENU-TAB-21") && !o.screen_has("windows") && o.mouse_on(); }),
               "clicking the tab row didn't open that shell");
        // a program that wants the mouse gets its clicks, in its own encoding
        o.type("printf '\\033[?1000h'; echo WANTS-MOUSE; sleep 1; printf '\\033[?1000l'\r");
        EXPECT(o.until([&] { return o.screen_has("WANTS-MOUSE"); }, 3000), "the program didn't run");
        o.drain(1500);
        // leaving: the terminal gets its mouse back
        o.type(kPrefix);
        o.type("d");
        EXPECT(o.until([&] { return o.exited(); }), "detach should end it");
        EXPECT(!o.mouse_on(), "leaving should give the terminal its mouse back");
        run_zero({"close", "native"});
    }

    if (want("a terminal with passive mouse tracking (2029): zero holds clicks, the wheel and selection never leave the terminal")) {
        section("a terminal with passive mouse tracking (2029): zero holds clicks, the wheel and selection never leave the terminal");
        Term o({zero_bin(), "open", "passive"});
        o.be_contour();
        EXPECT(o.wait_text("$"), "no prompt");
        o.drain(300);
        EXPECT(o.until([&] { return o.mouse_passive(); }), "zero should ask a passive-capable terminal for passive tracking");
        {  // a click on the bar works
            const int br = o.bar_row(), c = o.column_of(br, "＋");
            o.click(c + 1, br + 1);
            EXPECT(o.until([&] { return o.bar().find("2 ") != std::string::npos; }), "a click on ＋ didn't open a tab: '%s'", o.bar().c_str());
        }
        // the wheel: nothing to lend -- zero keeps holding, passively
        o.type("\x1b[<64;10;5M");
        o.drain(300);
        EXPECT(o.mouse_passive(), "a wheel tick shouldn't change how zero holds the mouse");
        // a program that wants the mouse: zero holds it fully while it runs, passively after
        o.type("printf '\\033[?1000h'; echo WANTS; sleep 1; printf '\\033[?1000l'\r");
        EXPECT(o.until([&] { return o.screen_has("WANTS") && o.mouse_on() && !o.mouse_passive(); }, 3000),
               "a program asking for the mouse needs zero to hold it fully (its wheel too)");
        EXPECT(o.until([&] { return o.mouse_passive(); }, 4000), "when the program let go, passive again");
        // the menu: zero needs the wheel there
        o.type(kPrefix);
        o.type("s");
        EXPECT(o.until([&] { return o.screen_has("windows") && o.mouse_on() && !o.mouse_passive(); }), "the menu should hold the mouse fully");
        o.type("\x1b");
        EXPECT(o.until([&] { return !o.screen_has("windows") && o.mouse_passive(); }), "after the menu, passive again");
        o.type(kPrefix);
        o.type("d");
        EXPECT(o.until([&] { return o.exited(); }), "detach should end it");
        EXPECT(!o.mouse_on() && !o.mouse_passive(), "leaving should turn passive tracking off");
        run_zero({"close", "passive"});
    }

    if (want("an answer that comes late or out of order (tmux, slow ssh) is never typed -- and a late yes to passive tracking counts")) {
        section("an answer that comes late or out of order (tmux, slow ssh) is never typed -- and a late yes to passive tracking counts");
        Term o({zero_bin(), "open", "late"});
        EXPECT(o.wait_text("$"), "no prompt");
        o.drain(300);
        EXPECT(!o.mouse_passive(), "this terminal said no to passive tracking");
        o.be_contour();
        o.type("\x1b[?1006;1$y\x1b[?2029;2$y");  // the answers, late
        o.type("echo AFTER-LATE\r");
        EXPECT(o.until([&] { return o.count_rows("AFTER-LATE") >= 2; }), "typing after a late answer didn't work");
        // other replies, late, some split mid-way, OSC and DCS ones too: never typed, never in the way
        o.type("\x1b]11;rgb:1e1e/1e1e/2e2e\x1b\\\x1bP>|kitty(0.36)");
        o.drain(50);
        o.type("\x1b\\\x1b[?62;22c\x1b[?0uecho AFTER-REPLIES\r");
        EXPECT(o.until([&] { return o.count_rows("AFTER-REPLIES") >= 2; }), "keys after late replies were held up or lost");
        EXPECT(!o.screen_has("rgb:") && !o.screen_has("kitty(") && !o.screen_has("62;22"), "a late reply was typed into the shell");
        // Alt+] (ESC ]) on its own is typing: it reaches the program
        o.type("cat -v\r");
        o.drain(150);
        o.type("\x1b]x\r");
        EXPECT(o.until([&] { return o.screen_has("^[]x"); }, 2000), "Alt+] was swallowed as if it were a reply");
        o.type("\x03");
        o.drain(150);
        EXPECT(!o.screen_has("2029") && !o.screen_has("$y"), "a late answer was typed into the shell");
        EXPECT(o.until([&] { return o.mouse_passive(); }), "a late yes to passive tracking should switch to it");
        o.type(kPrefix);
        o.type("d");
        EXPECT(o.until([&] { return o.exited(); }), "detach should end it");
        run_zero({"close", "late"});
    }

    if (want("a terminal without SGR mouse (the Linux console): the classic encoding, clicks still work")) {
        section("a terminal without SGR mouse (the Linux console): the classic encoding, clicks still work");
        setenv_for_terms = {"TERM=linux"};
        Term o({zero_bin(), "open", "console"});
        EXPECT(o.wait_text("$"), "no prompt");
        o.drain(300);
        EXPECT(o.until([&] { return o.mouse_on() && !o.mouse_sgr(); }), "on the console zero should ask for the classic encoding");
        const int br = o.bar_row(), c = o.column_of(br, "＋");
        o.click_classic(c + 1, br + 1);
        EXPECT(o.until([&] { return o.bar().find("2 ") != std::string::npos; }), "a classic click on ＋ didn't open a tab: '%s'", o.bar().c_str());
        o.type("echo STILL-TYPING\r");
        EXPECT(o.until([&] { return o.count_rows("STILL-TYPING") >= 2; }), "no stray mouse bytes should reach the shell");
        EXPECT(!o.screen_has("[M"), "a mouse report leaked into the shell");
        o.type(kPrefix);
        o.type("d");
        EXPECT(o.until([&] { return o.exited(); }), "detach should end it");
        setenv_for_terms.clear();
        run_zero({"close", "console"});
    }

    if (want("Mouse = terminal: the terminal keeps the mouse while zero is idle; zero takes it only while it's used")) {
        section("Mouse = terminal: the terminal keeps the mouse while zero is idle; zero takes it only while it's used");
        set_config("mouse { owner terminal }\n");
        Term o({zero_bin(), "open", "native2"});
        EXPECT(o.wait_text("$"), "no prompt");
        o.drain(400);
        EXPECT(!o.mouse_on(), "Mouse = terminal: zero shouldn't hold the mouse idle");
        o.type(kPrefix);
        EXPECT(o.until([&] { return o.mouse_on(); }), "⌃B should take the mouse (the keys on the bar are clickable)");
        o.type("\x1b");
        EXPECT(o.until([&] { return !o.mouse_on(); }), "esc should give the mouse back to the terminal");
        o.type(kPrefix);
        o.type("d");
        EXPECT(o.until([&] { return o.exited(); }), "detach should end it");
        run_zero({"close", "native2"});
        set_config("");
    }

    if (want("attach starts a server and a shell, the tab bar inline right under the prompt")) {
        section("attach starts a server and a shell, the tab bar inline right under the prompt");
        {  // these tests scroll back in zero's own view (Settings → Wheel = zero); kitty's native one is tested below
            set_config("mouse { owner zero wheel zero }\n");
        }
        Term a({zero_bin(), "attach", "work"});
        EXPECT(a.wait_text("$"), "no prompt");
        EXPECT(a.until([&] { return a.bar().find("⚡ work") != std::string::npos && a.bar().find("＋") != std::string::npos; }),
               "no tab bar: '%s'", a.bar().c_str());
        if (std::getenv("ZERO_E2E_DEBUG")) a.dump();
        EXPECT(a.bar_row() < a.rows() - 1, "the bar should float under short content, not sit at the bottom");
        EXPECT(a.row(a.bar_row() - 1).find("$") != std::string::npos, "the bar isn't right under the prompt");
        EXPECT(a.mouse_on() && a.mouse_sgr(), "zero holds the mouse (SGR) so the bar is clickable");

        section("idle mouse: hover lights a tab, the ⌃B chip opens the menu, ＋ asks for a name");
        {
            const int br = a.bar_row();
            const int col = a.column_of(br, "⌃B");
            EXPECT(col > 0, "no ⌃B menu chip: '%s'", a.bar().c_str());
            a.type("\x1b[<35;" + std::to_string(col + 1) + ";" + std::to_string(br + 1) + "M");  // motion over it
            a.drain(100);
            a.click(col + 1, br + 1);
            EXPECT(a.until([&] { return a.screen_has("windows"); }), "clicking ⌃B menu didn't open the panel");
            a.type("\x1b");
            EXPECT(a.until([&] { return !a.screen_has("windows"); }), "panel didn't close");
            a.drain();
        }

        section("⌃B never leaks to the program: split across reads, kitty, modifyOtherKeys");
        {
            // each form, then Esc; the shell must see none of it
            // (a lone ESC then the rest 80 ms later is indistinguishable from
            // pressing Esc and typing: terminals never split there)
            const char* forms[][2] = {{"\x1b[98", ";5u"},        // kitty, split mid-sequence
                                      {"\x1b[27;5", ";98~"},     // modifyOtherKeys, split
                                      {"\x1b[27;5;98~", ""},     // modifyOtherKeys (vim/neovim)
                                      {"\x1b[98;5:1u", ""}};    // kitty with an event type
            for (const auto& f : forms) {
                a.type(f[0]);
                if (*f[1]) {
                    a.drain(80);  // a separate read on zero's side (as over a slow link)
                    a.type(f[1]);
                }
                EXPECT(a.until([&] { return a.bar().find("detach") != std::string::npos; }),
                       "⌃B form %zu didn't arm the bar: '%s'", static_cast<std::size_t>(&f - forms), a.bar().c_str());
                a.type("\x1b");
                EXPECT(a.until([&] { return a.bar().find("⚡ work") != std::string::npos; }), "esc didn't disarm");
            }
            a.drain(200);
            EXPECT(!a.screen_has("98") && !a.screen_has("5u") && !a.screen_has("[27"), "part of ⌃B reached the shell");
            if (a.screen_has("98") || a.screen_has("5u")) a.dump();
        }

        section("⌃B alone turns the bar into clickable keys");
        {
            a.type(kPrefix);
            EXPECT(a.until([&] { return a.bar().find("detach") != std::string::npos; }), "armed bar doesn't show keys: '%s'",
                   a.bar().c_str());
            if (std::getenv("ZERO_E2E_DEBUG")) a.dump();
            a.type("\x1b");
            EXPECT(a.until([&] { return a.bar().find("work") != std::string::npos; }), "esc didn't disarm: '%s'", a.bar().c_str());
            a.drain();
        }

        section("the wheel scrolls back right where you are; typing or a click comes back");
        {
            a.type("for i in $(seq 1 60); do echo back$i; done\r");
            EXPECT(a.until([&] { return a.screen_has("back60"); }), "no output");
            a.drain();
            for (int k = 0; k < 3; ++k) a.type("\x1b[<64;10;3M");  // wheel up over the program
            EXPECT(a.until([&] { return a.screen_has("lines up"); }), "the wheel didn't scroll back");
            EXPECT(a.mouse_on(), "zero keeps the mouse while scrolled back (so a click can return)");
            EXPECT(a.bar_row() == a.rows() - 1, "scrolled back, the bar sits on the last row");
            a.type(" ");  // typing: live again, and the key goes on to the shell
            EXPECT(a.until([&] { return !a.screen_has("lines up"); }), "typing didn't return to live");
            a.type("\x7f");
            a.drain();
            for (int k = 0; k < 3; ++k) a.type("\x1b[<64;10;3M");
            EXPECT(a.until([&] { return a.screen_has("lines up"); }), "the wheel didn't scroll back again");
            a.clear_raw();
            a.click(20, 6);  // a plain click: live again
            EXPECT(a.until([&] { return !a.screen_has("lines up"); }, 2000), "a click didn't return to live");
            EXPECT(a.raw().find("\x1b]52;") == std::string::npos, "the click copied something");
            a.type("clear\r");
            a.drain(300);
            EXPECT(a.until([&] { return a.bar_row() < a.rows() - 1; }), "back live (and cleared), the bar should float inline again");
        }

        section("drag selects over the shell and copies (OSC 52)");
        {
            const int pr = a.bar_row();  // the prompt is just above the bar
            a.clear_raw();
            a.type("\x1b[<0;1;" + std::to_string(pr) + "M");
            a.type("\x1b[<32;2;" + std::to_string(pr) + "M");
            a.type("\x1b[<0;2;" + std::to_string(pr) + "m");
            EXPECT(a.until([&] { return a.raw().find("\x1b]52;c;") != std::string::npos; }), "no OSC 52 copy after a drag");
            EXPECT(a.raw().find("\x1b]52;c;JCA=") != std::string::npos || a.raw().find("\x1b]52;c;JA==") != std::string::npos,
                   "copied the wrong text");
            // ...and onto this machine's clipboard too (pbcopy on a Mac: Terminal ignores OSC 52)
            const auto copied = [] {
                std::string s;
                if (FILE* f = std::fopen((sock_dir + "/copied").c_str(), "r")) {
                    char b[256];
                    s.assign(b, std::fread(b, 1, sizeof b, f));
                    std::fclose(f);
                }
                return s;
            };
            EXPECT(a.until([&] { return copied() == "$ " || copied() == "$"; }, 2000), "the clipboard didn't get it: '%s'", copied().c_str());
            a.drain();
        }

        section("inline mouse: a click isn't a copy, a lost release is survived, a selection outlives output");
        {
            a.type("echo alpha beta gamma\r");
            EXPECT(a.wait_text("alpha beta gamma"), "no echo");
            a.drain();
            int r = -1;  // the output row (not the command line)
            for (int k = 0; k < a.rows(); ++k)
                if (a.row(k).starts_with("alpha beta gamma")) r = k;
            EXPECT(r >= 0, "output row not found");
            const std::string row1 = std::to_string(r + 1);
            // a plain click (press, release, same cell): nothing copied, nothing painted
            a.clear_raw();
            a.click(3, r + 1);
            a.drain(150);
            EXPECT(a.raw().find("\x1b]52;") == std::string::npos, "a click copied something");
            // a drag whose release never arrives (let go outside the window): the
            // next motion with no button held ends it, and it copies what was dragged
            a.clear_raw();
            a.type("\x1b[<0;1;" + row1 + "M");
            a.type("\x1b[<32;5;" + row1 + "M");
            a.type("\x1b[<35;9;" + row1 + "M");  // motion, no button: the release was lost
            EXPECT(a.until([&] { return a.raw().find("\x1b]52;c;") != std::string::npos; }), "a lost release left the drag hanging");
            EXPECT(a.raw().find("\x1b]52;c;YWxwaGE=") != std::string::npos, "copied the wrong text after a lost release");
            // a middle click pastes it, as the terminal would (bracketed or not)
            a.type("\x1b[<1;10;" + row1 + "M");
            a.type("\x1b[<1;10;" + row1 + "m");
            EXPECT(a.until([&] { return a.bar_row() > 0 && a.row(a.bar_row() - 1).find("alpha") != std::string::npos; }),
                   "middle click didn't paste: '%s'", a.bar_row() > 0 ? a.row(a.bar_row() - 1).c_str() : "");
            a.type("\x15");  // (^U: drop the pasted text)
            a.drain();
            // select "beta" by double click while a command is still to print:
            // its output comes after, and the selection stays on its word
            a.type("sleep 0.7; echo one; echo two\r");
            a.drain(100);
            for (int k = 0; k < a.rows(); ++k)
                if (a.row(k).starts_with("alpha beta gamma")) r = k;
            const int bc = a.column_of(r, "beta") + 2;
            a.click(bc, r + 1);
            a.click(bc, r + 1);
            a.drain(150);
            const auto lit = [&](int row, int col) {  // reversed: zero's selection paint
                const auto& cells = a.cells(row);
                return col < static_cast<int>(cells.size()) && (cells[static_cast<std::size_t>(col)].pen.attr & toe::term::Attr::Reverse) != toe::term::Attr::None;
            };
            EXPECT(lit(r, bc - 1), "double click didn't select the word");
            EXPECT(a.until([&] { for (int k = 0; k < a.rows(); ++k) if (a.row(k).starts_with("two")) return true; return false; }, 3000),
                   "no output");
            a.drain(200);
            int r2 = -1;
            for (int k = 0; k < a.rows(); ++k)
                if (a.row(k).starts_with("alpha beta gamma")) r2 = k;
            EXPECT(r2 >= 0 && lit(r2, bc - 1), "the selection didn't stay on its word after output (row %d → %d)", r, r2);
            EXPECT(r2 >= 0 && !lit(r2, 0), "the selection grew");
            // shift+right twice: the word's end moves on (" g"), ↵ copies "beta g"
            a.clear_raw();
            a.type("\x1b[1;2C");
            a.type("\x1b[1;2C");
            a.type("\r");
            EXPECT(a.until([&] { return a.raw().find("\x1b]52;c;") != std::string::npos; }), "shift+arrows then ↵ didn't copy");
            EXPECT(a.raw().find("\x1b]52;c;YmV0YSBn") != std::string::npos, "shift+arrows copied the wrong text: %s",
                   a.raw().substr(a.raw().rfind("\x1b]52;c;") == std::string::npos ? 0 : a.raw().rfind("\x1b]52;c;") + 7, 24).c_str());
            a.type("x\x7f");  // typing ends it
            a.drain(150);
            EXPECT(r2 < 0 || !lit(r2, bc - 1), "typing didn't clear the selection");
        }

        section("inline mouse: alt+drag selects a block; a link underlines under the pointer and opens");
        {
            a.type("printf 'ab12\\ncd34\\nef56\\n'; echo see https://example.com/x for more\r");
            EXPECT(a.wait_text("for more"), "no output");
            a.drain();
            int r = -1;
            for (int k = 0; k < a.rows(); ++k)
                if (a.row(k).starts_with("ab12")) r = k;
            EXPECT(r >= 0, "block rows not found");
            a.clear_raw();
            a.type("\x1b[<8;3;" + std::to_string(r + 1) + "M");   // alt+press on '1'
            a.type("\x1b[<40;4;" + std::to_string(r + 3) + "M");  // alt+drag to '6'
            a.type("\x1b[<8;4;" + std::to_string(r + 3) + "m");
            EXPECT(a.until([&] { return a.raw().find("\x1b]52;c;") != std::string::npos; }), "no copy after a block drag");
            EXPECT(a.raw().find("\x1b]52;c;MTIKMzQKNTY=") != std::string::npos, "the block copied the wrong text (want 12/34/56)");
            a.type("x\x7f");
            a.drain(150);
            // the URL: hover underlines it, ctrl+click opens it (ZERO_OPENER records it)
            int u = -1;
            for (int k = 0; k < a.rows(); ++k)
                if (a.row(k).starts_with("see https://")) u = k;
            EXPECT(u >= 0, "url row not found");
            const int uc = a.column_of(u, "example") + 1;
            a.clear_raw();
            a.type("\x1b[<35;" + std::to_string(uc) + ";" + std::to_string(u + 1) + "M");
            const auto underlined = [&](int col) {
                const auto& cells = a.cells(u);
                return (cells[static_cast<std::size_t>(col)].pen.attr & toe::term::Attr::Underline) != toe::term::Attr::None;
            };
            EXPECT(a.until([&] { return underlined(uc); }), "hovering the link didn't underline it");
            EXPECT(underlined(a.column_of(u, "https")) && !underlined(0), "the underline should cover the link, only the link");
            EXPECT(a.raw().find("\x1b]22;pointer") != std::string::npos, "no hand pointer over the link");
            a.type("\x1b[<35;1;" + std::to_string(u + 1) + "M");  // off it
            EXPECT(a.until([&] { return !underlined(uc); }), "leaving the link didn't take the underline off");
            a.type("\x1b[<16;" + std::to_string(uc) + ";" + std::to_string(u + 1) + "M");  // ctrl+click
            a.type("\x1b[<16;" + std::to_string(uc) + ";" + std::to_string(u + 1) + "m");
            const std::string opened = sock_dir + "/opened";
            std::string got;
            for (int k = 0; k < 40 && got.empty(); ++k) {
                a.pump(50);
                if (FILE* f = std::fopen(opened.c_str(), "r")) {
                    char buf[256];
                    got.assign(buf, std::fread(buf, 1, sizeof buf, f));
                    std::fclose(f);
                }
            }
            EXPECT(got.find("https://example.com/x") != std::string::npos, "ctrl+click didn't open the link: '%s'", got.c_str());
            a.drain();
        }

        section("scrolled back, an OSC 8 hyperlink (link text, not a URL) underlines and opens too");
        {
            std::remove((sock_dir + "/opened").c_str());
            a.type("printf '\\033]8;;https://zero.example/doc\\033\\\\click here\\033]8;;\\033\\\\\\n'; for i in $(seq 1 40); do echo fill$i; done\r");
            EXPECT(a.until([&] { return a.screen_has("fill40"); }), "no output");
            a.drain();
            for (int k = 0; k < 16; ++k) a.type("\x1b[<64;10;3M");
            EXPECT(a.until([&] { for (int k = 0; k < a.rows(); ++k) if (a.row(k).starts_with("click here")) return true; return false; }, 3000),
                   "the link's line didn't come into view");
            a.drain(150);
            int u = -1;
            for (int k = 0; k < a.rows(); ++k)
                if (a.row(k).starts_with("click here")) u = k;
            const std::string uy = std::to_string(u + 1);
            a.clear_raw();
            a.type("\x1b[<35;3;" + uy + "M");
            EXPECT(a.until([&] { return (a.cells(u)[2].pen.attr & toe::term::Attr::Underline) != toe::term::Attr::None; }),
                   "hovering the hyperlink in scrollback didn't underline it");
            a.type("\x1b[<16;3;" + uy + "M");
            a.type("\x1b[<16;3;" + uy + "m");
            std::string got;
            for (int k = 0; k < 40 && got.empty(); ++k) {
                a.pump(50);
                if (FILE* f = std::fopen((sock_dir + "/opened").c_str(), "r")) {
                    char buf[256];
                    got.assign(buf, std::fread(buf, 1, sizeof buf, f));
                    std::fclose(f);
                }
            }
            EXPECT(got == "https://zero.example/doc", "ctrl+click on the hyperlink opened '%s'", got.c_str());
            a.type("\x1b");
            EXPECT(a.until([&] { return !a.screen_has("lines up"); }), "esc didn't return");
            a.type("clear\r");
            a.drain(300);
        }

        section("inline, the menu drops down from the bar and leaves the screen where it is; closes cleanly");
        {
            // (the link's "opening ..." toast is timed: let it go first, or it
            // leaves the bar while the menu is open and the screens differ)
            EXPECT(a.until([&] { return !a.screen_has("opening https://"); }, 6000), "the toast never went");
            a.drain();
            // a screen that has stopped changing (a slow runner may still be drawing `clear`)
            std::string before = a.screen_text();
            for (int k = 0; k < 20; ++k) {
                a.drain(150);
                if (a.screen_text() == before) break;
                before = a.screen_text();
            }
            const int bar0 = a.bar_row(), hist0 = a.history_rows();
            a.type(kPrefix);
            a.type("s");
            EXPECT(a.until([&] { return a.screen_has("windows"); }), "panel not shown");
            if (std::getenv("ZERO_E2E_DEBUG")) a.dump();
            EXPECT(a.bar_row() == bar0, "inline, the bar stays put under the prompt (%d, was %d)", a.bar_row(), bar0);
            EXPECT(a.find_row(" windows ") > bar0, "the menu should hang under the bar");
            EXPECT(a.row(0) == before.substr(0, before.find('\n')), "inline, the menu took the window: '%s'", a.row(0).c_str());
            EXPECT(a.history_rows() == hist0, "opening the menu pushed the screen into scrollback (%d -> %d)", hist0, a.history_rows());
            a.type("\x1b");
            EXPECT(a.until([&] { return !a.screen_has("windows"); }), "panel didn't close");
            a.drain();
            EXPECT(a.screen_text() == before, "screen not restored after the drop-down");
            if (a.screen_text() != before) {
                std::fprintf(stderr, "    before:\n%s\n    after:\n", before.c_str());
                a.dump();
            }
        }

        section("output streams into the OUTER terminal's native scrollback, the bar follows it down and pins");
        a.type("for i in $(seq 1 300); do echo line$i; done\r");
        EXPECT(a.wait_text("line300"), "loop output missing");
        a.drain();
        EXPECT(a.history_has("line1") && a.history_has("line150"), "scrollback missing early lines (history %d)",
               a.history_rows());
        EXPECT(a.history_rows() >= 270, "history only %d rows", a.history_rows());
        EXPECT(!a.history_has("⚡ work"), "the bar leaked into scrollback");
        EXPECT(a.bar().find("work") != std::string::npos, "bar gone after output: '%s'", a.bar().c_str());
        EXPECT(a.bar_row() == a.rows() - 1, "a full screen should pin the bar to the last row");
        EXPECT(a.count_rows("⚡ work") == 1, "stale bar copies left on screen");
        EXPECT(a.row(a.rows() - 2).find("$") != std::string::npos, "prompt not just above the bar");

        section("keystroke round-trip latency");
        {
            std::vector<double> lat;
            for (int i = 0; i < 40; ++i) {
                const std::string ch(1, static_cast<char>('a' + i % 26));
                const auto t0 = steady_clock::now();
                a.type(ch);
                const std::string want = std::string("$ ") + std::string(static_cast<std::size_t>(i + 1), 'x');
                (void)want;
                a.pump(1000);
                lat.push_back(duration<double, std::micro>(steady_clock::now() - t0).count());
            }
            a.type("\x15");  // ^U: clear the line
            std::sort(lat.begin(), lat.end());
            std::printf("    echo latency p50 %.0f µs, p95 %.0f µs (client→server→pty→server→client)\n",
                        lat[lat.size() / 2], lat[lat.size() * 95 / 100]);
        }

        section("clear (ED 2) wipes the bar row on the terminal: zero redraws it under the prompt");
        a.type("printf '\\033[2J\\033[H'\r");  // ED 2 (not `clear`: its ED 3 would empty the history)
        a.drain(300);
        EXPECT(a.bar().find("work") != std::string::npos, "bar not redrawn after clear: '%s'", a.bar().c_str());
        EXPECT(a.bar_row() == 1, "after clear the bar belongs on row 2 (under the prompt), is on %d", a.bar_row());
        EXPECT(a.count_rows("⚡ work") == 1, "stale bar copies left on screen");

        section("detach keeps the window running and gives the terminal back");
        a.drain();
        a.type(kPrefix);
        a.type("d");
        EXPECT(a.until([&] { return a.exited(); }), "client did not exit on detach");
        EXPECT(a.count_rows("⚡ work") == 0, "bar left behind after detach");
        EXPECT(a.model_cursor_row() <= 2, "the shell's prompt should come back inline, right under the content");
    }

    if (want("re-attach replays history into native scrollback")) {
        section("re-attach replays history into native scrollback");
        Term b({zero_bin(), "attach", "work"});
        EXPECT(b.wait_text("$"), "no prompt after re-attach");
        b.drain();
        // (line300 and its neighbours were on screen when the ED 2 above erased them)
        EXPECT(b.history_has("line10") && b.history_has("line250") && !b.history_has("line300"),
               "replayed scrollback incomplete (history %d)", b.history_rows());
        if (std::getenv("ZERO_E2E_DEBUG")) {
            for (std::int64_t r = 0; r < b.history_rows(); r += 20) std::fprintf(stderr, "    h%04lld │%s\n", static_cast<long long>(r), b.line(r).c_str());
            b.dump();
        }

        section("a second tab, then back to the first (prefix c, prefix l): the screen is each tab's, the scrollback is never wiped");
        b.type(kPrefix);
        b.type("c");
        b.drain(300);
        b.type("echo SECOND-TAB\r");
        EXPECT(b.wait_text("SECOND-TAB"), "second tab didn't echo");
        EXPECT(b.history_has("line10"), "switching tabs wiped the terminal's scrollback");
        EXPECT(!b.screen_has("line250"), "the first tab's screen is still showing");
        b.type(kPrefix);
        b.type("l");
        EXPECT(b.until([&] { return b.bar_row() > 0 && !b.screen_has("SECOND-TAB"); }), "switch back didn't show the first tab");
        b.drain();
        EXPECT(b.history_has("line10") && b.history_has("SECOND-TAB"), "the scrollback should hold both, in the order you saw them");

        section("full-screen programs use the alternate screen, scrollback untouched");
        const int hist_before = b.history_rows();
        b.type("printf '\\033[?1049h\\033[2J\\033[HFULLSCREEN'; read x; printf '\\033[?1049l'\r");
        EXPECT(b.until([&] { return b.on_alt() && b.screen_has("FULLSCREEN"); }), "alt screen not entered");
        EXPECT(b.until([&] { return b.bar().find("⚡ work") != std::string::npos; }), "no bar on the alt screen");
        b.type("\r");
        EXPECT(b.until([&] { return !b.on_alt(); }), "alt screen not left");
        b.drain();
        EXPECT(b.history_rows() >= hist_before, "scrollback shrank: %d → %d", hist_before, b.history_rows());

        section("the panel opens inline off the bar (no alt screen), takes the mouse, closes cleanly");
        b.drain();
        const std::string before = b.screen_text();
        const int hist0 = b.history_rows();
        b.type(kPrefix);
        b.type("s");
        EXPECT(b.until([&] { return b.screen_has("windows"); }), "panel not shown");
        if (std::getenv("ZERO_E2E_DEBUG")) b.dump();
        EXPECT(!b.on_alt(), "the panel must be inline, not on the alternate screen");
        EXPECT(b.mouse_on(), "the panel should take the mouse while open");
        EXPECT(b.screen_has("New window") && b.screen_has("2 tabs") && b.screen_has("windows"), "panel missing its window and tabs");
        b.type("\x1b");
        EXPECT(b.until([&] { return !b.screen_has("windows"); }), "panel didn't close");
        b.drain();
        EXPECT(b.screen_text() == before, "rows under the panel not restored");
        if (b.screen_text() != before) b.dump();
        EXPECT(b.history_rows() == hist0, "the panel touched scrollback (%d → %d)", hist0, b.history_rows());

        section("a program that wants the mouse gets it, in its own encoding");
        {
            b.type("printf '\\033[?1000h'; echo MOUSE-ON; read -r x; printf '\\033[?1000l'\r");
            EXPECT(b.until([&] { return b.count_rows("MOUSE-ON") >= 2; }), "the program didn't start");
            b.drain(100);
            b.clear_raw();
            b.type("\x1b[<0;3;1M");  // left press at (3,1): program rows, never the bar
            b.type("\x1b[<0;3;1m");
            b.drain(200);
            // X10 encoding: ESC [ M <32+b> <32+x> <32+y>; the pty echoes it back (cooked mode)
            // the shell's `read` echoes the X10 report: ESC [ M <32+b> <32+x> <32+y>
            EXPECT(b.until([&] { return b.screen_has("^[[M #!"); }), "the press didn't reach the program re-encoded");
            b.type("\r");
            b.drain(200);
        }

        section("everything by mouse: click a tab on the bar, click a tab in the panel");
        b.type(kPrefix);
        b.type("s");
        EXPECT(b.until([&] { return b.screen_has("windows"); }), "panel not shown");
        {
            // the bar's tab 2
            const int col = b.column_of(b.bar_row(), "2 ");
            EXPECT(col > 0, "no tab 2 on the bar: '%s'", b.bar().c_str());
            b.click(col + 2, b.bar_row() + 1);
            EXPECT(b.until([&] { return b.screen_has("SECOND-TAB"); }), "clicking tab 2 didn't switch");
            b.drain();
        }
        b.type(kPrefix);
        b.type("s");
        EXPECT(b.until([&] { return b.screen_has("windows"); }), "panel not shown");
        {
            // a tab row in the panel: click tab 1 of this window
            int r = -1, col = 0;
            for (int y = 0; y < b.rows() - 1 && r < 0; ++y)
                if (int c = b.column_of(y, "│ 1 "); c > 2) { r = y; col = c + 3; }
            EXPECT(r >= 0, "no tab 1 row in the panel");
            if (std::getenv("ZERO_E2E_DEBUG")) { std::fprintf(stderr, "click row %d col %d\n", r, col); b.dump(); }
            if (r >= 0) b.click(col + 1, r + 1);
            EXPECT(b.until([&] { return b.history_has("line10"); }), "clicking the row didn't switch back");
            if (std::getenv("ZERO_E2E_DEBUG")) b.dump();
        }

        section("rename by mouse");
        b.drain();
        b.type(kPrefix);
        b.type("s");
        EXPECT(b.until([&] { return b.screen_has("windows"); }), "panel not shown");
        if (const int r = b.find_row("✎"); r >= 0) {
            b.click(b.column_of(r, "✎") + 1, r + 1);
            b.drain(200);
            b.type("\x15renamed\r");
            EXPECT(b.until([&] { return b.bar().find("renamed") != std::string::npos; }), "rename didn't show on the bar: '%s'",
                   b.bar().c_str());
            std::string renamed_list;
            run_zero({"ls"}, &renamed_list);
            EXPECT(renamed_list.find("renamed") != std::string::npos, "the server didn't retain the tab name:\n%s", renamed_list.c_str());
            bool saved_name = false;
            for (int i = 0; i < 100 && !saved_name; ++i) {
                std::string state;
                if (FILE* f = std::fopen((sock_dir + "/sock.state").c_str(), "rb")) {
                    char buf[65536];
                    for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) state.append(buf, n);
                    std::fclose(f);
                }
                saved_name = state.find("renamed") != std::string::npos;
                if (!saved_name) b.drain(30);
            }
            EXPECT(saved_name, "the renamed tab never reached the state file");
        } else {
            EXPECT(false, "no Rename button");
        }
        b.type("\x1b");
        b.drain();

        section("a second terminal running zero opens the globally most recently used window");
        {
            Term c({zero_bin(), "attach"});
            EXPECT(c.until([&] { return c.bar().find("⚡ work") != std::string::npos; }),
                   "bare `zero` in another terminal should open the latest window, work: '%s'", c.bar().c_str());
            EXPECT(!c.screen_has("New window"), "bare `zero` should open that window without covering it with the windows picker");
            EXPECT(c.wait_text("$"), "no prompt in the shared window");
            c.drain();
            c.type(kPrefix);
            c.type("d");
            EXPECT(c.until([&] { return c.exited(); }), "the second terminal didn't detach from the shared window");
        }

        section("✦ settings: everything by mouse, applied live, saved");
        {
            b.type(kPrefix);
            b.type("/");
            EXPECT(b.until([&] { return b.screen_has("New tab"); }), "the global finder didn't open");
            b.type("settings");
            EXPECT(b.until([&] { return b.screen_has("Settings"); }), "the finder didn't list Settings");
            b.drain(150);
            const int r = b.find_row("Settings");
            const int sc = b.column_of(r, "Settings");
            EXPECT(sc > 0, "Settings result not found on row %d: '%s'", r, b.row(r).c_str());
            b.click(sc + 1, r + 1);
            b.drain(300);
            if (std::getenv("ZERO_E2E_DEBUG")) b.dump();
            EXPECT(b.until([&] { return b.screen_has("Prefix key") && b.screen_has("Tab bar") && b.screen_has("Notifications"); }),
                   "settings page not shown, with its sections");
            if (std::getenv("ZERO_E2E_DEBUG")) b.dump();
            // a section in the sidebar: its settings, as the page
            {
                const int sr = b.find_row("Tab bar");
                b.click(b.column_of(sr, "Tab bar") + 1, sr + 1);
            }
            EXPECT(b.until([&] { return b.screen_has("Clock") && !b.screen_has("Prefix key"); }), "clicking a section didn't show its page");
            b.type("\x1b[<65;40;12M");  // wheel down: advance from Position to Clock
            b.type("l");
            EXPECT(b.until([&] { return b.screen_has("Clock: on · saved"); }), "the wheel didn't select the next setting");
            {
                const int rr = b.find_row("↺ off");
                b.click(b.column_of(rr, "↺ off") + 1, rr + 1);
            }
            EXPECT(b.until([&] { return b.screen_has("Clock: off · saved"); }), "wheel setting reset failed");
            if (std::getenv("ZERO_E2E_DEBUG")) b.dump();
            // the clock: click "on"
            int cr = -1;
            for (int y = b.find_row("Clock") + 1; y < b.rows() && cr < 0; ++y)
                if (b.row(y).find(" on ") != std::string::npos) cr = y;
            const int col = cr >= 0 ? b.column_of(cr, " on ") : -1;
            EXPECT(col > 0, "no clock choices");
            b.click(col + 1, cr + 1);
            EXPECT(b.until([&] { return b.screen_has("Clock: on · saved"); }), "change not confirmed");
            const std::string conf = read_config();
            EXPECT(conf.find("clock on") != std::string::npos, "settings file not written:\n%s", conf.c_str());
            EXPECT(conf.find("# Clock: off | on") != std::string::npos, "the file doesn't say what each setting can be:\n%s", conf.c_str());
            // changed: it says so, in the sidebar too, and ↺ puts the default back
            EXPECT(b.until([&] { return b.screen_has("↺ off") && b.screen_has("●1"); }), "a changed setting isn't marked, with a way back");
            {
                const int rr = b.find_row("↺ off");
                b.click(b.column_of(rr, "↺ off") + 1, rr + 1);
            }
            EXPECT(b.until([&] { return b.screen_has("Clock: off · saved") && !b.screen_has("↺ off"); }), "↺ didn't put the default back");
            b.type("l");  // and on again, by key
            EXPECT(b.until([&] { return b.screen_has("Clock: on · saved"); }), "→ didn't change the setting");
            // ⇥ walks the sections: two on from the tab bar's, the tabs'
            for (int k = 0; k < 2; ++k) {
                b.type("\t");
                b.drain(40);
            }
            EXPECT(b.until([&] { return b.screen_has("Closing a tab") && b.screen_has("New tabs open in"); }), "⇥ didn't go to the next sections");
            if (std::getenv("ZERO_E2E_DEBUG")) b.dump();
            // keyboard too: down to "Tab bar" and flip it with →
            b.type("\x1b");  // back to windows
            EXPECT(b.until([&] { return b.screen_has("New window"); }), "esc didn't go back to the windows list");
            b.type("\x1b");
            b.drain();
            EXPECT(b.until([&] { return b.bar().find(":") != std::string::npos; }), "no clock on the bar: '%s'", b.bar().c_str());
        }

        section("find anything: / then type a setting, a window, an action");
        {
            b.type(kPrefix);
            b.type("/");
            EXPECT(b.until([&] { return b.screen_has(" find ") && b.screen_has("New tab"); }), "⌃B / didn't open find");
            b.type("clock off");
            EXPECT(b.until([&] { return b.screen_has("Clock: off"); }), "no setting result for 'clock off'");
            if (std::getenv("ZERO_E2E_DEBUG")) b.dump();
            b.type("\r");
            EXPECT(b.until([&] { return b.screen_has("Clock: off · saved"); }), "↵ didn't apply the setting");
            b.type("\x1b");
            b.drain();
            // an action, by a few letters
            b.type(kPrefix);
            b.type("/");
            EXPECT(b.until([&] { return b.screen_has(" find "); }), "find didn't open again");
            b.type("keys");
            EXPECT(b.until([&] { return b.screen_has("Keys & mouse"); }), "no action result");
            b.type("\r");
            EXPECT(b.until([&] { return b.screen_has("keys & mouse") && b.screen_has("every window"); }), "↵ didn't run the action");
            b.type("\x1b");
            b.type("\x1b");
            b.drain();
        }

        section("✦ themes: the gallery tries each on live, ↵ keeps it, esc goes back");
        {
            const auto logo_bg = [&] {  // the bar's own ground, just past the window pill (▾ closed, ✕ open)
                const int r = b.bar_row();
                int c = b.column_of(r, "▾ ");
                if (c <= 0) c = b.column_of(r, "✕ ");
                return c > 0 ? b.bg_at(r, c + 1) : 0u;
            };
            const std::uint32_t mocha = logo_bg();
            EXPECT(mocha == 0x181825, "the bar isn't in zero's own colours to start: %06x", mocha);
            b.type(kPrefix);
            b.type("o");
            EXPECT(b.until([&] { return b.screen_has("Prefix key"); }), "no settings page");
            b.type("\x1b[B");
            b.type("\x1b[B");
            EXPECT(b.until([&] { return b.screen_has("Theme") && b.screen_has("Accent"); }), "↓ didn't reach the theme");
            b.drain(60);
            b.type("\r");
            EXPECT(b.until([&] { return b.screen_has(" themes ") && b.screen_has("type to filter"); }), "↵ on Theme didn't open the gallery");
            if (std::getenv("ZERO_E2E_DEBUG")) b.dump();
            {  // ↓ one at a time: every press tries the next theme on (the preview says which)
                const char* names[] = {"0x96f", "12-bit Rainbow", "3024 Day", "3024 Night", "Aardvark Blue", "Aardvark Ink",
                                       "Abernathy", "Acid Lime", "Adventure", "Adventure Time"};
                for (const char* want : names) {
                    b.type("\x1b[B");
                    const bool ok = b.until([&] {
                        for (int r = 0; r < b.rows(); ++r)
                            if (const auto row = b.row(r); row.find(std::string(want) + "  ") != std::string::npos &&
                                                            (row.find("● dark") != std::string::npos || row.find("○ light") != std::string::npos) &&
                                                            b.column_of(r, want) > 40)
                                return true;
                        return false;
                    }, 2000);
                    EXPECT(ok, "↓ in the gallery: the preview didn't move to %s", want);
                    if (!ok) {
                        b.dump();
                        break;
                    }
                }
                for (int k = 0; k < 10; ++k) b.type("\x1b[A");  // (back to the top for what follows)
                b.drain(300);
            }
            b.type("gruvbox dark");
            EXPECT(b.until([&] { return b.screen_has("Gruvbox Dark") && b.screen_has("of "); }), "filtering didn't narrow the gallery");
            // zero already wears it (a preview), before it's kept
            EXPECT(b.until([&] { return logo_bg() != mocha && logo_bg() != 0; }, 3000), "trying a theme on didn't recolour zero");
            EXPECT(read_config().find("theme gruvbox") == std::string::npos, "a theme only tried on was saved");
            if (std::getenv("ZERO_E2E_DEBUG")) b.dump();
            b.type("\r");
            EXPECT(b.until([&] { return b.screen_has("Theme: Gruvbox Dark"); }), "↵ didn't keep the theme: '%s'", b.bar().c_str());
            EXPECT(b.until([&] { return read_config().find("\n  theme gruvbox-dark\n") != std::string::npos; }), "the theme wasn't saved:\n%s",
                   read_config().c_str());
            b.drain(300);  // (the cross-fade lands)
            const std::uint32_t gruv = logo_bg();
            EXPECT(gruv != mocha, "the kept theme didn't stay");
            // try another on, then esc: back to the kept one
            b.type("\r");
            EXPECT(b.until([&] { return b.screen_has(" themes "); }), "the gallery didn't open again");
            b.type("\x1b[B");
            b.type("\x1b[B");
            b.type("\x1b[B");
            EXPECT(b.until([&] { return logo_bg() != gruv; }, 3000), "↓ didn't try the next theme on");
            b.type("\x1b");
            EXPECT(b.until([&] { return b.screen_has("Accent") && !b.screen_has(" themes "); }), "esc didn't go back to settings");
            EXPECT(b.until([&] { return logo_bg() == gruv; }, 3000), "esc didn't put the kept theme back: %06x", logo_bg());
            // and home again, by name
            b.type("\r");
            EXPECT(b.until([&] { return b.screen_has(" themes "); }), "the gallery didn't open a third time");
            b.type("zero");
            b.drain(100);
            b.type("\r");
            EXPECT(b.until([&] { return logo_bg() == mocha; }, 3000), "back to zero's own didn't restore its colours: %06x", logo_bg());
            b.type("\x1b");
            b.type("\x1b");
            b.drain();
        }

        section("keys panel");
        b.type(kPrefix);
        b.type("?");
        EXPECT(b.until([&] { return b.screen_has("every window") && b.screen_has("Windows"); }), "keys not shown");
        if (std::getenv("ZERO_E2E_DEBUG")) b.dump();
        b.type("\x1b");
        b.type("\x1b");
        EXPECT(b.until([&] { return !b.screen_has("keys & mouse"); }), "keys didn't close");
        b.drain();

        section("changing a setting keeps it selected (Mode reopens the panel)");
        b.type(kPrefix);
        b.type("o");
        EXPECT(b.until([&] { return b.screen_has("Prefix key"); }), "settings didn't open");
        const auto selected_is = [&](std::string_view label) {  // the selected setting: its title row starts with ▌
            for (int r = 0; r < b.rows(); ++r)
                if (const auto row = b.row(r); row.find("▌ " + std::string(label)) != std::string::npos) return true;
            return false;
        };
        EXPECT(b.until([&] { return selected_is("Mode"); }), "Mode should start selected");
        b.type("\x1b[C");  // →: fullscreen
        EXPECT(b.until([&] { return b.on_alt(); }, 4000), "Mode didn't switch to fullscreen");
        EXPECT(b.until([&] { return b.screen_has("Prefix key") && selected_is("Mode"); }), "the selection left Mode");
        b.type("\x1b[D");  // ←: inline again
        EXPECT(b.until([&] { return !b.on_alt() && b.screen_has("Prefix key") && selected_is("Mode"); }, 4000),
               "back to inline, the selection left Mode");
        b.type("\x1b");
        EXPECT(b.until([&] { return !b.screen_has("Prefix key"); }), "settings didn't close");
        b.drain();
        b.type(kPrefix);
        b.type("d");
        b.until([&] { return b.exited(); });
    }

    if (want("inline windows panel: full-width live preview above the list")) {
        section("inline windows panel: full-width live preview above the list");
        set_config("general { mode inline }\n");
        {
            Term n({zero_bin(), "open", "narrow"}, 58, 30);  // too narrow to stage: the classic menu
            EXPECT(n.wait_text("$"), "no prompt");
            n.type("printf '\\033[38;2;255;0;0mRED-TEXT\\033[0m\\n'\r");
            EXPECT(n.until([&] { return n.count_rows("RED-TEXT") >= 2; }), "the red line didn't print");
            n.drain();
            n.type(kPrefix);
            n.type("s");
            // the inline panel opens with the full-width preview above its list
            EXPECT(n.until([&] { return n.screen_has("New window") && n.count_rows("RED-TEXT") >= 3; }),
                   "no live preview of the screen");
            EXPECT(!n.on_alt(), "the inline windows panel should not switch to fullscreen mode");
            if (std::getenv("ZERO_E2E_DEBUG")) n.dump();
            const int list_row = n.find_row("New window");
            int pr = -1;
            for (int r = list_row - 1; r >= 0 && pr < 0; --r)
                if (n.row(r).find("RED-TEXT") != std::string::npos) pr = r;
            const int pc = pr >= 0 ? n.column_of(pr, "RED-TEXT") : 0;
            EXPECT(pr >= 0 && pr < list_row && pc > 0, "the preview should sit above the list in inline mode");
            EXPECT(pc > 0 && n.until([&] { return n.fg_at(pr, pc - 1) == 0xff0000; }, 1500),
                   "the preview lost the colour, or the fade never settled (fg %06x)", pc > 0 ? n.fg_at(pr, pc - 1) : 0);
            // ⌃Z zooms the selected tab; ⌃Z goes back without touching scrollback.
            // The zoom uses the terminal's alternate screen, preserving the inline screen below.
            const int hist_before_zoom = n.history_rows();
            n.type("\x1a");
            EXPECT(n.until([&] { return n.on_alt() && n.screen_has("windows"); }),
                   "Ctrl+Z should zoom the live tab and keep the tab-menu card visible");
            EXPECT(n.on_alt(), "inline, zooming should use the terminal's alternate screen");
            n.drain(100);
            EXPECT(n.screen_has("New window"), "zoom's floating menu card should still list its tabs");
            EXPECT(n.screen_has("✎") && n.screen_has("✕"), "zoom's floating menu card should retain row buttons");
            if (std::getenv("ZERO_E2E_DEBUG")) n.dump();
            EXPECT(n.row(0).find("⚡") != std::string::npos && n.row(0).find(" › ") != std::string::npos,
                   "zoomed, the header should sit on the window's top row: '%s'", n.row(0).c_str());
            const int header_col = n.column_of(0, "⚡");
            EXPECT(header_col > 0 && header_col < 58 / 3,
                   "zoomed, the shared header should be centered rather than right-aligned (col %d)", header_col);
            EXPECT(n.bar_row() == n.rows() - 1, "zoomed, the bar should be on the last row (it's on %d)", n.bar_row());
            n.type("\x1a");
            EXPECT(n.until([&] { return n.screen_has("New window"); }), "Ctrl+Z didn't go back to the list");
            n.drain(100);
            EXPECT(!n.on_alt() && n.history_rows() == hist_before_zoom, "unzoomed, your screen should be back, scrollback untouched (%d -> %d)",
                   hist_before_zoom, n.history_rows());
            EXPECT(n.screen_has("RED-TEXT"), "unzoomed, what was on screen didn't come back");
            EXPECT(!n.screen_has("⌃Z back"), "unzoomed, the zoom hint should be gone");
            // resizing with the menu open keeps it open, laid out for the new width
            n.resize(110, 30);
            EXPECT(n.until([&] { return n.screen_has("windows") && n.screen_has("New window"); }),
                   "after a resize the menu should still be open");
            n.drain(150);
            EXPECT(n.count_rows("╰─") == 1, "pieces of the old panel left on screen after the resize");
            if (std::getenv("ZERO_E2E_DEBUG")) n.dump();
            n.type("\x1b");
            EXPECT(n.until([&] { return !n.screen_has("New window"); }), "esc didn't close the panel");
            n.type(kPrefix);
            n.type("x");
            EXPECT(n.until([&] { return n.exited(); }), "closing the only tab should close the window");
        }
        set_config("");
    }

    if (want("fullscreen mode: the whole window, the wheel scrolls the tab's history, leaving restores the terminal")) {
        section("fullscreen mode: the whole window, the wheel scrolls the tab's history, leaving restores the terminal");
        // the setting, as the ✦ page would write it
        set_config("general { mode fullscreen }\n");
        Term f({"/bin/sh", "-c", "echo BEFORE-ZERO; exec " + std::string(zero_bin()) + " open full"});
        EXPECT(f.until([&] { return f.on_alt() && f.bar_row() == f.rows() - 1 && f.bar().find("⚡ full") != std::string::npos; }),
               "fullscreen should take the window, bar on the last row: alt=%d '%s'", f.on_alt(), f.bar().c_str());
        f.type("for i in $(seq 1 200); do echo hist$i; done\r");
        EXPECT(f.until([&] { return f.screen_has("hist200"); }), "no output");
        f.drain();
        EXPECT(!f.screen_has("hist100"), "hist100 shouldn't be on screen yet");
        for (int k = 0; k < 12; ++k) f.type("\x1b[<64;10;5M");  // wheel up, 36 rows
        EXPECT(f.until([&] { return f.screen_has("lines up") && f.screen_has("hist1"); }), "the wheel didn't show the history");
        if (std::getenv("ZERO_E2E_DEBUG")) f.dump();
        {  // the history selects like live output: double click a word, it copies, it rides the wheel
            f.drain(100);
            int hr = -1;
            for (int k = 1; k < f.rows() - 1 && hr < 0; ++k)
                if (f.row(k).starts_with("hist")) hr = k;
            EXPECT(hr > 0, "no history row");
            const std::string word = f.row(hr);
            f.clear_raw();
            f.click(2, hr + 1);
            f.click(2, hr + 1);
            EXPECT(f.until([&] { return f.raw().find("\x1b]52;c;") != std::string::npos; }), "double click in the history didn't copy");
            const auto lit = [&](int row) {
                const auto& cells = f.cells(row);
                return !cells.empty() && f.bg_at(row, 1) != f.bg_at(row, cells.size() - 1);
            };
            EXPECT(lit(hr), "the word isn't shown selected");
            f.type("\x1b[<64;10;5M");  // the wheel: the view moves 3 rows, the selection with its text
            EXPECT(f.until([&] { return hr + 3 < f.rows() - 1 && f.row(hr + 3) == word && lit(hr + 3); }),
                   "the selection didn't follow its text as the view scrolled");
            f.type("\x1b[<65;10;5M");
            f.drain(100);
        }
        {  // a line that wrapped: a triple click takes all of it, copied as one line; shift+arrows select too
            f.type("x\x7f");  // live again
            EXPECT(f.until([&] { return !f.screen_has("lines up"); }), "not live");
            f.type("printf 'W%.0s' $(seq 1 130); echo; echo after-wrap; for i in $(seq 1 3); do echo pad$i; done\r");
            EXPECT(f.until([&] { return f.screen_has("pad3"); }), "no wrapped output");
            f.drain();
            for (int k = 0; k < 1; ++k) f.type("\x1b[<64;10;5M");  // 3 rows up: the wrapped line's both rows in view
            EXPECT(f.until([&] { return f.screen_has("lines up"); }), "no history");
            f.drain(150);
            int wr = -1;  // the wrapped line's second row
            for (int k = 1; k < f.rows() - 1; ++k)
                if (f.row(k).starts_with("WWWW") && k > 0 && f.row(k - 1).starts_with("WWWW")) wr = k;
            EXPECT(wr > 0, "the wrapped line isn't in view");
            f.clear_raw();
            for (int k = 0; k < 3; ++k) f.click(3, wr + 1);
            EXPECT(f.until([&] { return f.raw().find("\x1b]52;c;") != std::string::npos; }), "triple click didn't copy");
            // the second click copies the word, the third the line: wait for the
            // line's copy (the last), not whichever comes first
            const auto last_b64 = [&] {
                const auto at = f.raw().rfind("\x1b]52;c;");
                if (at == std::string::npos) return std::size_t{0};
                const auto end = f.raw().find_first_of("\x1b\a", at + 7);
                return end == std::string::npos ? std::size_t{0} : end - at - 7;
            };
            f.until([&] { return last_b64() == 176; }, 3000);
            {
                const auto at = f.raw().rfind("\x1b]52;c;") + 7;
                const auto end = f.raw().find_first_of("\x1b\a", at);
                const std::size_t b64 = end - at;  // 130 W's: 176 base64 chars (no newline in it)
                EXPECT(b64 == 176, "the wrapped line wasn't copied whole, as one line (%zu base64 chars: %s)", b64,
                       f.raw().substr(at, std::min<std::size_t>(b64, 200)).c_str());
            }
            f.clear_raw();
            f.type("\x1b[1;2D");  // shift+left: a keyboard selection starts at the last text
            f.type("\x1b[1;2D");
            f.type("\r");
            EXPECT(f.until([&] { return f.raw().find("\x1b]52;c;") != std::string::npos; }), "shift+arrows then ↵ didn't copy");
            EXPECT(f.screen_has("lines up"), "↵ after a keyboard selection should stay scrolled back");
        }
        f.type("x");  // typing: back to live, and the key goes to the shell
        EXPECT(f.until([&] { return !f.screen_has("lines up") && f.screen_has("hist200"); }), "typing didn't return to live");
        f.type("\x7f");
        // Shift+PgUp too
        f.type("\x1b[5;2~");
        EXPECT(f.until([&] { return f.screen_has("lines up"); }), "shift+pgup didn't scroll");
        f.type("\x1b");
        EXPECT(f.until([&] { return !f.screen_has("lines up"); }), "esc didn't return to live");
        // search the history: as you type it finds the newest match, n the next older
        f.type("\x1b[5;2~");
        EXPECT(f.until([&] { return f.screen_has("lines up"); }), "shift+pgup didn't scroll");
        f.type("/hist12");
        const auto lit = [&](std::string_view what, std::uint32_t colour) {
            for (int y = 0; y < f.rows(); ++y) {
                std::string row = f.row(y);
                if (row.ends_with("▐")) row.resize(row.size() - std::string_view("▐").size());  // (the scrollbar)
                while (!row.empty() && row.back() == ' ') row.pop_back();
                if (row == what) return f.bg_at(y, 0) == colour;
            }
            return false;
        };
        EXPECT(f.until([&] { return f.screen_has("/ hist12") && lit("hist129", 0xfab387); }), "typing didn't find the newest match (hist129)");
        EXPECT(lit("hist128", 0xf9e2af), "the other matches in view aren't lit");
        f.type("\r");
        f.type("n");
        EXPECT(f.until([&] { return lit("hist128", 0xfab387); }), "n didn't move to the next older match");
        f.type("N");
        EXPECT(f.until([&] { return lit("hist129", 0xfab387); }), "N didn't move back");
        if (std::getenv("ZERO_E2E_DEBUG")) f.dump();
        f.type("\x1b");
        EXPECT(f.until([&] { return !f.screen_has("lines up") && !f.screen_has("/ hist12"); }), "esc didn't return to live");
        // ⌃B h from live: straight into a search
        f.type(kPrefix);
        f.type("h");
        f.type("hist7");
        EXPECT(f.until([&] { return f.screen_has("/ hist7") && lit("hist79", 0xfab387); }), "⌃B h didn't search");
        f.type("\x1b");
        f.type("\x1b");
        EXPECT(f.until([&] { return !f.screen_has("/ hist7"); }), "esc esc didn't return to live");
        // a full-screen program inside still works: its switch is a repaint
        f.type("printf '\\033[?1049h\\033[2J\\033[HINNER-ALT'; read x; printf '\\033[?1049l'\r");
        EXPECT(f.until([&] { return f.row(0) == "INNER-ALT"; }), "the program's alternate screen didn't show");
        f.type("\r");
        // (INNER-ALT stays in the echoed command line: look for the screen it painted, alone on row 1)
        EXPECT(f.until([&] { return f.row(0) != "INNER-ALT" && f.screen_has("hist190") && f.screen_has("printf '"); }),
               "leaving the program's screen didn't restore the shell's");
        f.type(kPrefix);
        f.type("d");
        EXPECT(f.until([&] { return !f.on_alt(); }), "detach should leave the alternate screen");
        f.drain();
        EXPECT(f.screen_has("BEFORE-ZERO"), "the terminal wasn't given back as it was");
        // back to inline for the rest
        set_config("");
    }

    if (want("inline in kitty: the wheel scrolls kitty's own scrollback, zero keeps the mouse, a click comes back")) {
        section("inline in kitty: the wheel scrolls kitty's own scrollback, zero keeps the mouse, a click comes back");
        setenv_for_terms = {"TERM=xterm-kitty"};
        Term k({zero_bin(), "open", "kit"});
        k.be_kitty(true);
        setenv_for_terms.clear();
        EXPECT(k.wait_text("$"), "no prompt");
        EXPECT(k.until([&] { return k.kitty_cmds() >= 1; }), "zero never asked kitty whether it may scroll it");
        k.type("for i in $(seq 1 80); do echo kit$i; done\r");
        EXPECT(k.until([&] { return k.screen_has("kit80"); }), "no output");
        k.drain();
        for (int n = 0; n < 4; ++n) k.type("\x1b[<64;10;5M");  // wheel up ×4
        EXPECT(k.until([&] { return k.kitty_up() == 12; }), "kitty wasn't scrolled 12 rows up (%d)", k.kitty_up());
        EXPECT(k.mouse_on(), "zero should keep the mouse: clicks work while kitty is scrolled back");
        EXPECT(!k.screen_has("lines up"), "zero's own history view shouldn't show: this is the terminal's scrollback");
        k.type("\x1b[<65;10;5M");  // wheel down: 3 rows
        EXPECT(k.until([&] { return k.kitty_up() == 9; }), "wheel down didn't scroll kitty down (%d)", k.kitty_up());
        // a click: back to the bottom, and the click isn't a selection or the program's
        k.clear_raw();
        k.click(20, 6);
        EXPECT(k.until([&] { return k.kitty_up() == 0 && k.kitty_cmds() >= 1; }), "a click didn't bring kitty back to the bottom");
        k.drain(150);
        EXPECT(k.raw().find("\x1b]52;") == std::string::npos, "the returning click copied something");
        // the next click is a click again: double click selects
        k.clear_raw();
        const int r = k.find_row("kit80");
        k.click(3, r + 1);
        k.click(3, r + 1);
        EXPECT(k.until([&] { return k.raw().find("\x1b]52;c;") != std::string::npos; }), "after coming back, clicks don't select");
        k.type(kPrefix);
        k.type("d");
        EXPECT(k.until([&] { return k.exited(); }), "detach should end it");

        // kitty that hasn't allowed it: the mouse is lent (as elsewhere), and zero says how to allow it
        setenv_for_terms = {"TERM=xterm-kitty"};
        Term n({zero_bin(), "open", "kit"});
        n.be_kitty(false);
        setenv_for_terms.clear();
        EXPECT(n.wait_text("$"), "no prompt");
        n.drain(300);
        n.type("\x1b[<64;10;5M");
        EXPECT(n.until([&] { return !n.mouse_on(); }), "refused: the wheel should lend the mouse");
        EXPECT(n.until([&] { return n.bar().find("Set up native") != std::string::npos; }),
               "no hint about setting it up: '%s'", n.bar().c_str());
        // the settings page says so too, with the button; on this (fake) kitty it writes kitty.conf
        n.type("x\x7f");
        n.type(kPrefix);
        n.type("o");
        EXPECT(n.until([&] { return n.screen_has("Prefix key"); }), "no settings page");
        for (int k = 0; k < 3; ++k) n.type("\t");  // to Mouse & scrolling
        EXPECT(n.until([&] { return n.screen_has("Set up native scrolling") && n.mouse_on(); }), "no setup button on the settings page");
        n.drain(300);  // (the fade, and the page settled: the click lands on what's drawn)
        {
            const int r = n.find_row("Set up native scrolling");
            n.click(n.column_of(r, "Set up native") + 2, r + 1);
        }
        std::string kconf;
        for (int k = 0; k < 100 && kconf.find("scroll-window") == std::string::npos; ++k) {  // (5 s: sanitizer builds are slow)
            n.pump(50);
            if (FILE* f = std::fopen((sock_dir + "/.config/kitty/kitty.conf").c_str(), "r")) {
                char buf[4096];
                kconf.assign(buf, std::fread(buf, 1, sizeof buf, f));
                std::fclose(f);
            }
        }
        EXPECT(kconf.find("remote_control_password \"\" scroll-window") != std::string::npos, "Set up didn't write kitty.conf:\n%s", kconf.c_str());
        if (kconf.empty()) n.dump();
        EXPECT(n.until([&] { return n.bar().find("kitty.conf") != std::string::npos; }), "no word on what was done: '%s'", n.bar().c_str());
        n.type("\x1b");
        EXPECT(n.until([&] { return !n.screen_has("Set up native"); }), "esc didn't leave the settings page");
        n.type("\x1b");
        EXPECT(n.until([&] { return !n.screen_has("windows"); }), "esc didn't close the menu");
        n.type(kPrefix);
        n.type("d");
        EXPECT(n.until([&] { return n.exited(); }), "detach should end it");
        run_zero({"close", "kit"});
    }

    if (want("the first zero ever shows every key, once")) {
        section("the first zero ever shows every key, once");
        setenv_for_terms = {"ZERO_NO_TOUR=0"};  // (later in the list: wins over the base env's 1)
        Term f({zero_bin(), "open", "tour"});
        EXPECT(f.until([&] { return f.screen_has("keys & mouse") && f.screen_has("every window"); }, 6000),
               "the first zero didn't open the help screen");
        f.type("\x1b");
        EXPECT(f.until([&] { return !f.screen_has("keys & mouse"); }), "esc didn't close it");
        EXPECT(f.wait_text("$"), "no prompt after the tour");
        f.type(kPrefix);
        f.type("d");
        EXPECT(f.until([&] { return f.exited(); }), "detach should end it");
        Term g({zero_bin(), "open", "tour"});
        setenv_for_terms.clear();
        EXPECT(g.wait_text("$"), "no prompt");
        g.drain(800);
        EXPECT(!g.screen_has("keys & mouse"), "the help screen came back a second time");
        g.type(kPrefix);
        g.type("d");
        EXPECT(g.until([&] { return g.exited(); }), "detach should end it");
        run_zero({"close", "tour"});
    }

    if (want("inline in WezTerm: set up, the wheel scrolls its own scrollback too (zero keeps the mouse)")) {
        section("inline in WezTerm: set up, the wheel scrolls its own scrollback too (zero keeps the mouse)");
        setenv_for_terms = {"TERM_PROGRAM=WezTerm", "WEZTERM_PANE=1"};
        Term z({zero_bin(), "open", "wez"});
        z.be_wezterm(true);
        setenv_for_terms.clear();
        EXPECT(z.wait_text("$"), "no prompt");
        z.type("for i in $(seq 1 60); do echo wez$i; done\r");
        EXPECT(z.until([&] { return z.screen_has("wez60"); }), "no output");
        z.drain(300);
        for (int n = 0; n < 2; ++n) z.type("\x1b[<64;10;5M");
        EXPECT(z.until([&] { return z.kitty_up() == 6; }), "WezTerm wasn't scrolled 6 rows up (%d)", z.kitty_up());
        EXPECT(z.mouse_on(), "zero should keep the mouse in WezTerm too");
        z.click(20, 6);
        EXPECT(z.until([&] { return z.kitty_up() == 0; }), "a click didn't bring WezTerm to the bottom");
        z.type(kPrefix);
        z.type("d");
        EXPECT(z.until([&] { return z.exited(); }), "detach should end it");
        run_zero({"close", "wez"});
    }

    if (want("any other terminal: the lend ends on a click back into the window (focus), a key, or a moment")) {
        section("any other terminal: the lend ends on a click back into the window (focus), a key, or a moment");
        Term w({zero_bin(), "open", "focus"});
        EXPECT(w.wait_text("$"), "no prompt");
        w.drain();
        w.clear_raw();
        w.type("\x1b[<64;10;1M");
        EXPECT(w.until([&] { return !w.mouse_on(); }), "the wheel should lend the mouse");
        EXPECT(w.raw().find("\x1b[?1004h") != std::string::npos, "zero should ask for focus reports while it lends the mouse");
        w.type("\x1b[O");  // away (the click went to another window)
        w.type("\x1b[I");  // and back: a click into this window
        EXPECT(w.until([&] { return w.mouse_on(); }, 600), "coming back to the window didn't take the mouse back");
        w.drain(150);
        EXPECT(!w.screen_has("[I") && !w.screen_has("[O"), "focus reports reached the shell");
        w.type(kPrefix);
        w.type("d");
        EXPECT(w.until([&] { return w.exited(); }), "detach should end it");
        run_zero({"close", "focus"});
    }

    if (want("zero.vibe: saved from an editor, applied at once; a mistake is named and the rest still applies")) {
        section("zero.vibe: saved from an editor, applied at once; a mistake is named and the rest still applies");
        Term c({zero_bin(), "open", "cfg"});
        EXPECT(c.wait_text("$"), "no prompt");
        c.drain(300);
        set_config("bar {\n  clock on   # the time, on the bar\n}\n");
        EXPECT(c.until([&] { return c.bar().find(":") != std::string::npos && c.bar().find("applied") != std::string::npos; }, 4000),
               "saving zero.vibe didn't apply: '%s'", c.bar().c_str());
        set_config("bar { clock off\n");  // broken
        EXPECT(c.until([&] { return c.bar().find("kept as it was") != std::string::npos; }, 4000), "a broken file wasn't reported: '%s'", c.bar().c_str());
        set_config("bar { colour red clock on }\n");
        EXPECT(c.until([&] { return c.bar().find("no such setting") != std::string::npos; }, 4000),
               "an unknown key wasn't named: '%s'", c.bar().c_str());
        c.type(kPrefix);
        c.type("d");
        EXPECT(c.until([&] { return c.exited(); }), "detach should end it");
        run_zero({"close", "cfg"});
        set_config("");
    }

    if (want("inline, Wheel = terminal (not kitty): the mouse is lent; typing, or a moment, takes it back")) {
        section("inline, Wheel = terminal (not kitty): the mouse is lent; typing, or a moment, takes it back");
        set_config("mouse { owner zero wheel terminal }\n");
        Term w({zero_bin(), "open", "wt"});
        EXPECT(w.wait_text("$"), "no prompt");
        w.drain();
        w.type("\x1b[<64;10;1M");  // wheel over the program
        EXPECT(w.until([&] { return !w.mouse_on(); }), "the wheel should hand the mouse to the terminal");
        EXPECT(w.bar().find("scrollback") != std::string::npos, "the bar should say the mouse is lent: '%s'", w.bar().c_str());
        w.type(" ");
        w.type("\x7f");
        EXPECT(w.until([&] { return w.mouse_on(); }), "typing should take the mouse back");
        w.drain();
        w.type("\x1b[<64;10;1M");
        EXPECT(w.until([&] { return !w.mouse_on(); }), "the wheel should lend the mouse again");
        const auto lent_at = steady_clock::now();
        EXPECT(w.until([&] { return w.mouse_on(); }, 4000), "the mouse never came back by itself");
        const auto took = duration_cast<milliseconds>(steady_clock::now() - lent_at).count();
        EXPECT(took < 2500, "the mouse took %lld ms to come back (clicks are lost meanwhile)", static_cast<long long>(took));
        EXPECT(w.bar().find("scrollback") == std::string::npos, "the bar still says scrollback: '%s'", w.bar().c_str());
        w.type(kPrefix);
        w.type("d");
        EXPECT(w.until([&] { return w.exited(); }), "detach should end it");
        run_zero({"close", "wt"});
        set_config("");
    }

    if (want("inline, Wheel = zero: the wheel shows zero's history, and clicks keep working there")) {
        section("inline, Wheel = zero: the wheel shows zero's history, and clicks keep working there");
        set_config("mouse { owner zero wheel zero }\n");
        Term w({zero_bin(), "open", "wz"});
        EXPECT(w.wait_text("$"), "no prompt");
        w.type("for i in $(seq 1 80); do echo wz$i; done; sleep 1.2; for i in $(seq 1 40); do echo late$i; done\r");
        EXPECT(w.until([&] { return w.screen_has("wz80"); }), "no output");
        w.drain();
        for (int k = 0; k < 6; ++k) w.type("\x1b[<64;10;5M");  // wheel up
        EXPECT(w.until([&] { return w.screen_has("lines up"); }), "the wheel didn't open zero's history");
        EXPECT(w.until([&] { return w.screen_has("18 lines up"); }), "six quick wheel turns should be 18 rows up (some were lost)");
        {  // output while you read: the view stays on the same lines, as native scrollback does
            const std::string reading = w.row(3);
            EXPECT(w.until([&] { return w.screen_has("new output"); }, 4000), "no note of the new output");
            EXPECT(w.until([&] { return w.screen_has("58 lines up"); }, 3000), "the view didn't follow its text up as output came");
            EXPECT(w.row(3) == reading, "the lines being read moved: '%s' became '%s'", reading.c_str(), w.row(3).c_str());
        }
        EXPECT(w.mouse_on(), "zero should keep the mouse (nothing lent)");
        EXPECT(w.bar_row() == w.rows() - 1, "the bar should sit on the last row under the history");
        if (std::getenv("ZERO_E2E_DEBUG")) w.dump();
        int hr = -1;
        for (int k = 1; k < w.rows() - 1 && hr < 0; ++k)
            if (w.row(k).starts_with("wz")) hr = k;
        EXPECT(hr > 0, "no history row");
        w.clear_raw();
        w.click(2, hr + 1);
        w.click(2, hr + 1);
        EXPECT(w.until([&] { return w.raw().find("\x1b]52;c;") != std::string::npos; }), "a double click in the history didn't copy");
        // a click on the bar works straight away: back to live, and the click is the bar's
        const int cm = w.column_of(w.bar_row(), "⌃B");
        w.click(cm + 1, w.bar_row() + 1);
        EXPECT(w.until([&] { return w.screen_has("windows") && !w.screen_has("lines up"); }), "clicking the bar from the history didn't open the menu");
        w.type("\x1b");
        EXPECT(w.until([&] { return !w.screen_has("windows"); }), "menu didn't close");
        w.type(kPrefix);
        w.type("d");
        EXPECT(w.until([&] { return w.exited(); }), "detach should end it");
        run_zero({"close", "wz"});
        set_config("");
    }

    if (want("no bytes leak: mouse reports in flight at exit, a late cursor reply, a mouse report split over a slow link")) {
        section("no bytes leak: mouse reports in flight at exit, a late cursor reply, a mouse report split over a slow link");
        // 1. moving the mouse as zero exits: the reports on their way must not reach the shell after it
        {
            Term l({"/bin/sh", "-c", std::string(zero_bin()) + " open leak; echo AFTER-ZERO; exec cat -v"});
            EXPECT(l.wait_text("$"), "no prompt");
            EXPECT(l.until([&] { return l.mouse_on(); }), "zero doesn't hold the mouse");
            l.type(kPrefix);
            l.type("d");
            for (int k = 0; k < 400 && l.mouse_on(); ++k) {  // like a terminal: report until told to stop
                l.type("\x1b[<35;" + std::to_string(10 + k % 50) + ";5M");
                l.pump(1);
            }
            EXPECT(l.until([&] { return l.screen_has("AFTER-ZERO"); }), "zero didn't exit");
            l.drain(300);
            l.type("\r");
            l.drain(300);
            EXPECT(!l.screen_has("[<35"), "mouse reports leaked into the next program");
            if (l.screen_has("[<35")) l.dump();
        }
        // 2. a slow terminal answers the cursor query after zero stopped waiting
        {
            Term s({"/bin/sh", "-c", "exec " + std::string(zero_bin()) + " open slow"});
            s.mute_replies(600);
            EXPECT(s.wait_text("$"), "no prompt");
            s.drain(200);
            s.send_held();  // the reply, late
            s.drain(200);
            s.type("echo TYPED\r");
            EXPECT(s.until([&] { return s.count_rows("TYPED") >= 2; }), "typing doesn't work");
            EXPECT(!s.screen_has("R echo") && !s.screen_has(";1R"), "the late cursor reply reached the shell");
            // 3. a mouse report split by a slow link, its tail a second later
            s.type("\x1b[<35;1");
            s.drain(1300);
            s.type("7;3M");
            s.drain(300);
            s.type("echo CLEAN\r");
            EXPECT(s.until([&] { return s.count_rows("CLEAN") >= 2; }), "typing doesn't work after");
            EXPECT(!s.screen_has("7;3M") && !s.screen_has(";3M"), "a split mouse report's tail reached the shell");
            if (s.screen_has(";3M") || s.screen_has(";1R")) s.dump();
            s.type(kPrefix);
            s.type("x");
            s.until([&] { return s.exited(); });
        }
        run_zero({"close", "leak"});
    }

    if (want("split frames: ⌃B | and ⌃B -, each a shell; click to focus, drag a border, ⌃B x closes one")) {
        section("split frames: ⌃B | and ⌃B -, each a shell; click to focus, drag a border, ⌃B x closes one");
        Term p({zero_bin(), "open", "frames"}, 100, 30);
        EXPECT(p.wait_text("$"), "no prompt");
        p.type("echo LEFT-FRAME\r");
        EXPECT(p.until([&] { return p.count_rows("LEFT-FRAME") >= 2; }), "no output");
        p.type(kPrefix);
        p.type("|");
        // fullscreen now (frames need the window), a vertical border down the middle
        EXPECT(p.until([&] { return p.on_alt() && p.row(5).find("│") != std::string::npos; }), "no split: %s", p.row(5).c_str());
        EXPECT(p.until([&] { return p.bar().find("⊞2") != std::string::npos; }), "the bar should show the tab has 2 frames: '%s'", p.bar().c_str());
        p.drain(300);
        // A split starts as a second view of LEFT-FRAME; q gives the focused frame its own shell.
        p.type(kPrefix);
        p.type("q");
        p.drain(300);
        p.type("echo RIGHT-FRAME\r");
        EXPECT(p.until([&] { return p.count_rows("RIGHT-FRAME") >= 2; }), "the new frame doesn't type");
        const int border = static_cast<int>(p.row(5).find("│"));
        {
            const int r = p.find_row("RIGHT-FRAME");
            EXPECT(p.column_of(r, "RIGHT-FRAME") > 40, "the new frame should be on the right");
            EXPECT(p.row(p.find_row("LEFT-FRAME")).find("LEFT-FRAME") < 40, "the first frame should stay on the left");
        }
        if (std::getenv("ZERO_E2E_DEBUG")) p.dump();
        // click the left frame: it gets the keys
        p.click(5, 10);
        p.drain(200);
        p.type("echo BACK-LEFT\r");
        EXPECT(p.until([&] { const int r = p.find_row("BACK-LEFT"); return r >= 0 && p.column_of(r, "BACK-LEFT") < 40; }),
               "a click didn't move the keys to the left frame");
        {  // drag across the left frame's row, past the border: it selects only the left frame's text
            p.drain(200);
            const int r = p.find_row("LEFT-FRAME");
            p.clear_raw();
            p.type("\x1b[<0;1;" + std::to_string(r + 1) + "M");
            p.drain(150);  // (the server says it's a selection)
            p.type("\x1b[<32;30;" + std::to_string(r + 1) + "M");
            p.type("\x1b[<32;95;" + std::to_string(r + 1) + "M");  // over the border, into the right frame
            p.type("\x1b[<0;95;" + std::to_string(r + 1) + "m");
            EXPECT(p.until([&] { return p.raw().find("\x1b]52;c;") != std::string::npos; }), "dragging in a frame didn't copy");
            const auto at = p.raw().rfind("\x1b]52;c;") + 7;
            const std::string b64 = p.raw().substr(at, p.raw().find_first_of("\x1b\a", at) - at);
            // the left frame's row is "$ echo LEFT-FRAME" (or the output LEFT-FRAME): never the right frame's text
            EXPECT(b64 == "JCBlY2hvIExFRlQtRlJBTUU=" || b64 == "TEVGVC1GUkFNRQ==", "copied more than the left frame: %s", b64.c_str());
        }
        // ⌃B - in the left frame: it splits top and bottom
        p.type(kPrefix);
        p.type("-");
        EXPECT(p.until([&] { for (int y = 8; y < 22; ++y) if (p.row(y).starts_with("──") || p.row(y).starts_with("─ ")) return true; return false; }), "no horizontal split");
        EXPECT(p.until([&] { return p.bar().find("⊞3") != std::string::npos; }), "3 frames on the bar: '%s'", p.bar().c_str());
        // drag the vertical border left by 10 columns (its 1-based column is the byte index of "│" counted in cells)
        const int bcol = p.column_of(5, "│");
        p.type("\x1b[<0;" + std::to_string(bcol) + ";6M");
        p.type("\x1b[<32;" + std::to_string(bcol - 10) + ";6M");
        p.type("\x1b[<0;" + std::to_string(bcol - 10) + ";6m");
        EXPECT(p.until([&] { return p.column_of(5, "│") == bcol - 10; }), "dragging the border didn't move it (%d -> %d)", bcol,
               p.column_of(5, "│"));
        (void)border;
        // the keyboard: ⌃B ⇧→ moves the border right, more ⇧→ keep going
        {
            const int before = p.column_of(5, "│");
            p.click(5, 3);  // the top-left frame has the keys
            p.drain(150);
            p.type(kPrefix);
            p.type("\x1b[1;2C");
            EXPECT(p.until([&] { return p.column_of(5, "│") > before; }), "⌃B ⇧→ didn't move the border (%d)", p.column_of(5, "│"));
            const int once = p.column_of(5, "│");
            p.type("\x1b[1;2C");
            EXPECT(p.until([&] { return p.column_of(5, "│") > once; }), "a second ⇧→ didn't keep resizing");
            p.drain(200);
            EXPECT(!p.screen_has("[1;2C") && !p.screen_has("1;2C"), "part of ⇧→ reached the shell");
        }
        // double-click the border: even again (the middle of 100 columns)
        {
            const int c = p.column_of(5, "│");
            p.click(c, 6);
            p.click(c, 6);
            EXPECT(p.until([&] { return std::abs(p.column_of(5, "│") - 50) <= 1; }), "double-click didn't even the split (%d)", p.column_of(5, "│"));
        }
        // double-click in a frame: the word (as in any terminal), never past the frame; ⌃B z zooms it
        {
            p.drain(450);
            const int r = p.find_row("LEFT-FRAME");
            const int c = p.column_of(r, "LEFT-FRAME") + 2;
            p.clear_raw();
            p.click(c, r + 1);
            p.click(c, r + 1);
            EXPECT(p.until([&] { return p.raw().find("\x1b]52;c;") != std::string::npos; }), "double-click in a frame didn't select");
            const auto at = p.raw().rfind("\x1b]52;c;") + 7;
            const std::string b64 = p.raw().substr(at, p.raw().find_first_of("\x1b\a", at) - at);
            EXPECT(b64 == "TEVGVC1GUkFNRQ==", "double-click copied %s, not the word LEFT-FRAME", b64.c_str());
        }
        p.type(kPrefix);
        p.type("z");
        EXPECT(p.until([&] { return p.column_of(5, "│") == 0 && p.column_of(15, "│") == 0; }), "⌃B z didn't zoom the frame");
        p.type(kPrefix);
        p.type("z");
        EXPECT(p.until([&] { return p.column_of(5, "│") > 0; }), "⌃B z again didn't unzoom");
        // the menu previews a split tab whole: its frames and the border between them
        p.type(kPrefix);
        p.type("s");
        EXPECT(p.until([&] { return p.screen_has("● live") || p.screen_has("frames ›"); }), "no preview");
        p.drain(300);
        if (std::getenv("ZERO_E2E_DEBUG")) p.dump();
        p.type("\x1b");
        EXPECT(p.until([&] { return !p.screen_has("New window"); }), "esc didn't close the menu");
        // the server dies with the tab split: it comes back split, three shells
        {
            bool on_disk = false;
            for (int i = 0; i < 100 && !on_disk; ++i) {
                std::string st;
                if (FILE* f = std::fopen((sock_dir + "/sock.state").c_str(), "rb")) {
                    char buf[65536];
                    for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) st.append(buf, n);
                    std::fclose(f);
                }
                on_disk = st.find("RIGHT-FRAME") != std::string::npos && st.find("(#") != std::string::npos;
                if (!on_disk) p.pump(50);
            }
            EXPECT(on_disk, "the split was never saved");
            EXPECT(kill_server_hard(), "couldn't find the server to kill");
            EXPECT(p.until([&] { return p.count_rows("zero restarted") >= 3 && p.bar().find("⊞3") != std::string::npos; }, 10000),
                   "the split tab didn't come back as it was: '%s'", p.bar().c_str());
            p.type("echo AFTER-CRASH\r");
            EXPECT(p.until([&] { return p.count_rows("AFTER-CRASH") >= 2; }), "the restored frames don't type");
            if (std::getenv("ZERO_E2E_DEBUG")) p.dump();
        }
        // ⌃B x closes the focused frame; back to 2
        p.type(kPrefix);
        p.type("x");
        EXPECT(p.until([&] { return p.bar().find("⊞2") != std::string::npos; }), "⌃B x didn't close a frame: '%s'", p.bar().c_str());
        p.type(kPrefix);
        p.type("x");
        EXPECT(p.until([&] { return p.bar().find("⊞") == std::string::npos; }), "the last split didn't go: '%s'", p.bar().c_str());
        EXPECT(p.until([&] { return !p.on_alt(); }), "one frame again: back to inline");
        if (std::getenv("ZERO_E2E_DEBUG")) p.dump();
        p.type(kPrefix);
        p.type("x");
        p.until([&] { return p.exited(); });
    }

    if (want("scrollback stays inside the focused fullscreen frame")) {
        section("scrollback stays inside the focused fullscreen frame");
        Term p({zero_bin(), "open", "frame-history"}, 100, 30);
        EXPECT(p.wait_text("$"), "no prompt");
        p.type("for i in $(seq 1 60); do echo LEFT-HIST-$((i*37+11)); done\r");
        EXPECT(p.until([&] { return p.screen_has("LEFT-HIST-2231"); }), "the shell didn't fill its history");
        p.type(kPrefix);
        p.type("|");
        EXPECT(p.until([&] { return p.on_alt() && p.bar().find("⊞2") != std::string::npos; }), "no split");
        p.drain(300);
        p.type(kPrefix);
        p.type("q");
        p.drain(300);
        p.type("echo RIGHT-LIVE-$((80+8))\r");
        EXPECT(p.until([&] { return p.screen_has("RIGHT-LIVE-88"); }), "the new frame didn't run its own shell");

        for (int i = 0; i < 20; ++i) {
            p.type("\x1b[<64;25;5M");  // wheel up in the left frame
            p.drain(40);
        }
        EXPECT(p.until([&] { return p.screen_has("LEFT-HIST-48") && p.screen_has("RIGHT-LIVE-88"); }, 5000),
               "scrolling the left frame hid its old output or blanked the right frame");
        EXPECT(p.screen_has("lines up"), "the focused frame doesn't show its scroll position");

        p.type("\x1b");
        p.drain(150);
        p.type(kPrefix);
        p.type("d");
        EXPECT(p.until([&] { return p.exited(); }), "detach should end it");
        run_zero({"close", "frame-history"});
    }

    if (want("frames take the window, one frame gives it back: split -> fullscreen, joined -> inline, per tab")) {
        // The rule: a tab split into frames needs the whole window (fullscreen);
        // a tab of one frame is inline, under your prompt, in your scrollback.
        // It follows the tab you're looking at, whichever way it changes.
        section("frames take the window, one frame gives it back: split -> fullscreen, joined -> inline, per tab");
        Term p({zero_bin(), "open", "modes"}, 100, 30);
        EXPECT(p.wait_text("$"), "no prompt");
        p.type("echo BEFORE-SPLIT\r");
        EXPECT(p.until([&] { return p.count_rows("BEFORE-SPLIT") >= 2; }), "no output");
        const auto one_frame_inline = [&](const char* how, const char* text) {
            EXPECT(p.until([&] { return !p.on_alt() && p.bar().find("⊞") == std::string::npos; }), "%s: not back inline", how);
            p.drain(300);
            EXPECT(p.count_rows("│") == 0, "%s: the frames' border was left on the inline screen", how);
            EXPECT(p.screen_has(text) || p.history_has(text), "%s: the tab's text (%s) didn't come back", how, text);
            if (std::getenv("ZERO_E2E_DEBUG")) p.dump();
        };
        // lines <prefix>1..60, each exactly once in the terminal (screen + its scrollback)
        const auto each_line_once = [&](const char* prefix, const char* how) {
            int missing = 0, doubled = 0;
            for (int i = 1; i <= 60; ++i) {
                const std::string want = prefix + std::to_string(i);
                int n = 0;
                for (std::int64_t a = 0; a < p.model_top() + p.rows(); ++a) {
                    std::string l = p.line(a);
                    while (!l.empty() && l.back() == ' ') l.pop_back();
                    n += l == want;
                }
                missing += n == 0;
                doubled += n > 1;
            }
            EXPECT(missing == 0 && doubled == 0, "%s: of 60 lines printed meanwhile, %d missing from your scrollback, %d twice", how, missing,
                   doubled);
        };
        const auto split = [&](const char* key) {
            p.type(kPrefix);
            p.type(key);
            EXPECT(p.until([&] { return p.on_alt() && p.bar().find("⊞2") != std::string::npos; }), "⌃B %s didn't go fullscreen with 2 frames", key);
            p.drain(300);
        };

        // 1. split, then the new frame's shell exits; the original is still there
        split("|");
        p.type(kPrefix);
        p.type("q");  // create a distinct shell in the new frame
        p.drain(300);
        p.type("exit\r");
        one_frame_inline("the new frame exited", "BEFORE-SPLIT");

        // 2. split, then the FIRST frame's shell exits (the other frame becomes the tab)
        split("-");
        p.type(kPrefix);
        p.type("q");  // the new frame starts on the first frame's shell; make it independent
        p.drain(300);
        p.type("echo IN-THE-HEIR\r");  // the new frame's shell: it lives on
        EXPECT(p.until([&] { return p.count_rows("IN-THE-HEIR") >= 2; }), "the new frame doesn't type");
        p.click(5, 3);  // the top frame: the tab's own shell
        p.drain(200);
        p.type("exit\r");
        one_frame_inline("the tab's own frame exited", "IN-THE-HEIR");

        // 3. per tab: a split tab is fullscreen, its neighbour of one frame is inline
        split("|");
        p.type(kPrefix);
        p.type("c");  // a new tab: one frame
        EXPECT(p.until([&] { return !p.on_alt() && p.bar().find("2 ") != std::string::npos; }), "a one-frame tab next to a split one isn't inline");
        p.drain(300);
        p.type(kPrefix);
        p.type("p");  // back to the split tab
        EXPECT(p.until([&] { return p.on_alt() && p.bar().find("⊞2") != std::string::npos; }), "back on the split tab: not fullscreen");
        p.drain(300);

        // 4. ⌃B x closes the focused frame: the other one is left, inline -- and
        //    what it printed while split is in your scrollback, each line once
        p.click(5, 10);  // the left frame (the tab's): it prints, then the right one goes
        p.drain(200);
        p.type("for i in $(seq 1 60); do echo WHILE-SPLIT-$i; done\r");
        EXPECT(p.until([&] { return p.screen_has("WHILE-SPLIT-60"); }), "no output in the frame");
        p.drain(300);
        p.click(70, 10);  // the right frame: ⌃B x closes it
        p.drain(200);
        p.type(kPrefix);
        p.type("x");
        one_frame_inline("⌃B x left one frame", "WHILE-SPLIT-60");
        each_line_once("WHILE-SPLIT-", "joined back inline");
        p.type("echo STILL-TYPING\r");
        EXPECT(p.until([&] { return p.count_rows("STILL-TYPING") >= 2; }), "inline again, the tab doesn't type");

        // 5. Mode set to fullscreen: joining keeps it fullscreen (the setting wins)
        set_config("general { mode fullscreen }\n");
        EXPECT(p.until([&] { return p.on_alt(); }, 4000), "Mode fullscreen didn't take the window");
        split("|");
        p.type(kPrefix);
        p.type("x");
        EXPECT(p.until([&] { return p.bar().find("⊞") == std::string::npos; }), "⌃B x didn't join");
        p.drain(400);
        EXPECT(p.on_alt(), "Mode fullscreen: one frame again should stay fullscreen");
        p.type("for i in $(seq 1 60); do echo IN-FULLSCREEN-$i; done\r");
        EXPECT(p.until([&] { return p.screen_has("IN-FULLSCREEN-60"); }), "no output in fullscreen");
        p.drain(300);
        set_config("");
        EXPECT(p.until([&] { return !p.on_alt(); }, 4000), "Mode back to inline didn't give the window back");
        p.drain(400);
        each_line_once("IN-FULLSCREEN-", "Mode back to inline");

        p.type(kPrefix);
        p.type("d");
        EXPECT(p.until([&] { return p.exited(); }), "detach should end it");
        run_zero({"close", "modes"});
    }

    if (want("shells are the window's, frames show them: one frame showing another shell stays inline; ⌃B ] [ step, ⌃B b picks, ⌃B q hides, closing a tab keeps a shell shown elsewhere")) {
        section("shells are the window's, frames show them: one frame showing another shell stays inline; ⌃B ] [ step, ⌃B b picks, ⌃B q hides, closing a tab keeps a shell shown elsewhere");
        Term p({zero_bin(), "open", "bufs"}, 100, 30);
        EXPECT(p.wait_text("$"), "no prompt");
        p.type("echo ONE-$((40+2))\r");
        EXPECT(p.until([&] { return p.screen_has("ONE-42"); }), "tab 1 doesn't type");
        p.type(kPrefix);
        p.type("c");
        EXPECT(p.until([&] { return p.bar().find("2 ") != std::string::npos; }), "no second tab");
        p.drain(300);
        p.type("echo TWO-$((40+3))\r");
        EXPECT(p.until([&] { return p.screen_has("TWO-43"); }), "tab 2 doesn't type");
        p.drain(200);

        // ] : tab 2's frame shows tab 1's buffer -- still inline, its text here
        p.type(kPrefix);
        p.type("]");
        EXPECT(p.until([&] { return p.screen_has("ONE-42"); }), "⌃B ] didn't show tab 1's buffer");
        p.drain(300);
        EXPECT(!p.on_alt(), "one frame showing another buffer should stay inline");
        EXPECT(!p.screen_has("another terminal"), "⌃B ]: one terminal, yet the bar says another one has the tab's size");
        EXPECT(p.count_rows("│") == 0, "a frame border on the inline screen");
        p.type("for i in $(seq 1 60); do echo SHOWN-$i; done\r");  // typed into tab 1's shell, through tab 2
        EXPECT(p.until([&] { return p.screen_has("SHOWN-60"); }), "typing didn't reach the buffer shown");
        p.drain(300);
        {
            int missing = 0, doubled = 0;
            for (int i = 1; i <= 60; ++i) {
                const std::string want = "SHOWN-" + std::to_string(i);
                int n = 0;
                for (std::int64_t a = 0; a < p.model_top() + p.rows(); ++a) {
                    std::string l = p.line(a);
                    while (!l.empty() && l.back() == ' ') l.pop_back();
                    n += l == want;
                }
                missing += n == 0;
                doubled += n > 1;
            }
            EXPECT(missing == 0 && doubled == 0, "another buffer inline: of 60 lines, %d missing from scrollback, %d twice", missing, doubled);
        }

        // [ : back to its own buffer, inline, its own text
        p.type(kPrefix);
        p.type("[");
        EXPECT(p.until([&] { return p.screen_has("TWO-43"); }), "⌃B [ didn't come back to tab 2's own buffer");
        p.drain(300);
        EXPECT(!p.on_alt(), "back on its own buffer: not inline");
        p.type("echo OWN-$((40+4))\r");
        EXPECT(p.until([&] { return p.screen_has("OWN-44"); }), "its own shell doesn't type");

        // b : the picker, filtered to buffers; ↵ shows the one picked
        p.type(kPrefix);
        p.type("b");
        EXPECT(p.until([&] { return p.screen_has("show shell here"); }), "⌃B b didn't open the buffer picker");
        p.drain(200);
        p.type("\x1b[A");  // the other shell: tab 1 (this window, not here)
        p.type("\r");
        EXPECT(p.until([&] { return !p.screen_has("show shell here") && p.screen_has("SHOWN-60"); }), "↵ in the picker didn't show tab 1's shell");
        p.drain(300);
        EXPECT(!p.on_alt(), "picked inline: still inline");

        // | in the picker: beside -- two frames take the window; x: inline again
        p.type(kPrefix);
        p.type("b");
        EXPECT(p.until([&] { return p.screen_has("show shell here"); }), "⌃B b again");
        p.drain(200);
        p.type("\x16");  // ⌃V
        EXPECT(p.until([&] { return p.on_alt() && p.bar().find("⊞2") != std::string::npos; }), "⌃V in the picker didn't split with that buffer");
        p.drain(300);
        p.type(kPrefix);
        p.type("x");  // closes the new frame: the shell only it showed ends
        EXPECT(p.until([&] { return !p.on_alt() && p.bar().find("⊞") == std::string::npos; }), "⌃B x didn't join back inline");
        p.drain(300);
        EXPECT(p.count_rows("│") == 0, "joined: a border left inline");

        // q: hides the shell shown here -- a fresh shell takes the frame,
        // inline, and the hidden one still runs
        p.type(kPrefix);
        p.type("q");
        p.drain(400);
        EXPECT(!p.on_alt(), "put away: not inline");
        p.type("echo AFTER-Q-$((40+5))\r");
        EXPECT(p.until([&] { return p.screen_has("AFTER-Q-45"); }), "after ⌃B q the frame doesn't type");
        p.drain(300);

        // shells are the window's: a new tab shows the other shell beside its
        // own; the tab that shell came from closes -- the shell runs on here
        p.type(kPrefix);
        p.type("c");
        p.drain(500);
        p.type(kPrefix);
        p.type("b");
        EXPECT(p.until([&] { return p.screen_has("show shell here"); }), "⌃B b, to show the other shell beside");
        p.drain(200);
        p.type("\x1b[A");
        p.type("\x1b[A");  // the recently used shell from tab 2, after the hidden and tab 1 shells
        p.type("\x16");  // ⌃V
        EXPECT(p.until([&] { return p.on_alt() && p.bar().find("⊞2") != std::string::npos; }), "⌃V didn't show the other shell beside");
        p.drain(300);
        p.type(kPrefix);
        p.type("p");  // the tab it came from
        p.drain(500);
        p.type(kPrefix);
        p.type("x");  // closes it; its shell is shown in the new tab's frame, so it runs on there
        EXPECT(p.until([&] { return p.screen_has("AFTER-Q-45") && p.bar().find("⊞2") != std::string::npos; }, 4000),
               "closing a tab lost its shell, shown in another tab");
        p.drain(300);
        p.type("echo SURVIVED-$((40+6))\r");  // (the focus: the new frame, the shell that lived on)
        EXPECT(p.until([&] { return p.screen_has("SURVIVED-46"); }), "the shell that lived on doesn't type");

        p.type(kPrefix);
        p.type("d");
        EXPECT(p.until([&] { return p.exited(); }), "detach should end it");
        run_zero({"close", "bufs"});
    }

    if (want("q opens a fresh shell in the focused frame without losing the split; the old shell stays available")) {
        section("q opens a fresh shell in the focused frame without losing the split; the old shell stays available");
        Term p({zero_bin(), "open", "new-here"}, 100, 30);
        EXPECT(p.wait_text("$"), "no prompt");
        p.type(kPrefix);
        p.type("|");
        EXPECT(p.until([&] { return p.on_alt() && p.bar().find("⊞2") != std::string::npos; }), "no split");
        p.drain(300);
        p.type("echo OLD-FRAME-$((20+1)); sleep 999\r");
        EXPECT(p.until([&] { return p.screen_has("OLD-FRAME-21"); }), "the split shell doesn't run");
        const auto old_shell_in_both_frames = [&] {
            const int r = p.find_row("OLD-FRAME-21");
            if (r < 0) return false;
            const std::string row = p.row(r);
            const auto first = row.find("OLD-FRAME-21");
            return first != std::string::npos && row.find("OLD-FRAME-21", first + 1) != std::string::npos;
        };
        EXPECT(p.until(old_shell_in_both_frames), "the new frame didn't initially show the same live shell");

        p.type(kPrefix);
        p.type("q");
        EXPECT(p.until([&] {
            return p.on_alt() && p.bar().find("⊞2") != std::string::npos && p.bar().find("hidden") == std::string::npos;
        }), "q didn't create a new shell in the focused frame while keeping the old one visible");
        p.drain(300);
        p.type("echo NEW-FRAME-$((20+2))\r");
        EXPECT(p.until([&] {
            const int r = p.find_row("NEW-FRAME-22");
            return r >= 0 && p.column_of(r, "NEW-FRAME-22") > 40;
        }), "the fresh shell isn't active in the same frame");

        p.type(kPrefix);
        p.type("b");
        EXPECT(p.until([&] { return p.screen_has("show here"); }), "the shell picker didn't open");
        p.drain(200);
        p.type("\x1b[A");  // select the original shell, not the one already here
        p.type("\r");
        EXPECT(p.until([&] { return !p.screen_has("show here") && old_shell_in_both_frames(); }),
               "the shell picker didn't switch this frame back to the original shell");

        p.type(kPrefix);
        p.type("d");
        EXPECT(p.until([&] { return p.exited(); }), "detach should end it");
        run_zero({"close", "new-here"});
    }

    if (want("fullscreen shell picker previews each selected shell live")) {
        section("fullscreen shell picker previews each selected shell live");
        set_config("general { mode fullscreen }\n");
        Term p({zero_bin(), "open", "shell-preview"}, 120, 30);
        EXPECT(p.wait_text("$"), "no prompt");
        p.type("echo PREVIEW-ALPHA-$((20+1))\r");
        EXPECT(p.until([&] { return p.screen_has("PREVIEW-ALPHA-21"); }), "first shell didn't print its marker");
        p.type(kPrefix);
        p.type("c");
        EXPECT(p.until([&] { return p.bar().find("2 ") != std::string::npos; }), "no second tab");
        p.drain(300);
        p.type("echo PREVIEW-BETA-$((20+2))\r");
        EXPECT(p.until([&] { return p.screen_has("PREVIEW-BETA-22"); }), "second shell didn't print its marker");

        p.type(kPrefix);
        p.type("b");
        EXPECT(p.until([&] { return p.screen_has("show here"); }), "fullscreen shell picker didn't open");
        EXPECT(p.screen_has("tab 2"), "the shell row doesn't identify its home tab");
        const int shell_row = p.find_row("tab 2");
        const std::string shell_line = shell_row >= 0 ? p.row(shell_row) : "";
        // (process, folder, home tab; no "new now" for a shell seconds old -- the age says something only after a minute)
        EXPECT(p.screen_has("idle") && !p.screen_has("new now") &&
                   (shell_line.find('/') != std::string::npos || shell_line.find('~') != std::string::npos),
               "fullscreen shell rows hid the process or folder, or printed a meaningless age");
        const int home_column = shell_row >= 0 ? p.column_of(shell_row, "tab 2") : 0;
        EXPECT(home_column > 80, "fullscreen shell panel misplaced its home-tab column (%d)", home_column);
        if (std::getenv("ZERO_E2E_DEBUG")) p.dump();
        EXPECT(!p.screen_has("zoom"), "fullscreen shell picker offered a redundant preview zoom");
        EXPECT(p.until([&] { return p.screen_has("PREVIEW-BETA-22") && !p.screen_has("PREVIEW-ALPHA-21"); }),
               "the picker didn't start on this frame's current shell");
        const int preview_row = p.find_row("PREVIEW-BETA-22");
        EXPECT(preview_row >= 0 && preview_row < shell_row && p.column_of(preview_row, "PREVIEW-BETA-22") < 20,
               "fullscreen preview isn't above the full-width shell list: preview row %d, list row %d", preview_row, shell_row);
        p.type("\x1b[A");
        EXPECT(p.until([&] { return p.screen_has("PREVIEW-ALPHA-21") && !p.screen_has("PREVIEW-BETA-22"); }),
               "moving to the other shell didn't update the live preview");
        p.type("\x1b[B");
        EXPECT(p.until([&] { return p.screen_has("PREVIEW-BETA-22") && !p.screen_has("PREVIEW-ALPHA-21"); }),
               "moving back to this frame's shell didn't update the live preview");
        p.type("\x1b[A");
        EXPECT(p.until([&] { return p.screen_has("PREVIEW-ALPHA-21") && !p.screen_has("PREVIEW-BETA-22"); }),
               "moving back didn't restore the other shell's preview");
        p.type("\r");
        EXPECT(p.until([&] { return !p.screen_has("show here") && p.screen_has("PREVIEW-ALPHA-21"); }),
               "Enter didn't switch this frame to the previewed shell");

        p.type(kPrefix);
        p.type("d");
        EXPECT(p.until([&] { return p.exited(); }), "detach should end it");
        run_zero({"close", "shell-preview"});
        set_config("");
    }

    if (want("inline shell picker shows live above the list without changing scrollback")) {
        section("inline shell picker shows live above the list without changing scrollback");
        Term p({zero_bin(), "open", "shell-inline"}, 120, 30);
        EXPECT(p.wait_text("$"), "no prompt");
        p.type("echo SHELL-LIVE-ABOVE\r");
        EXPECT(p.until([&] { return p.screen_has("SHELL-LIVE-ABOVE"); }), "the shell didn't print its marker");
        const int history_before = p.history_rows();
        p.type(kPrefix);
        p.type("b");
        const bool shell_rows_shown = p.until([&] {
            const int row = p.find_row("tab 1");
            const std::string shell_line = row >= 0 ? p.row(row) : "";
            return p.screen_has("show here") && p.screen_has("idle") && !p.screen_has("new now") &&
                   (shell_line.find('/') != std::string::npos || shell_line.find('~') != std::string::npos) &&
                   p.screen_has("here") && p.screen_has("tab 1");
        });
        EXPECT(shell_rows_shown, "the shell row omitted process, folder, status or home tab:\n%s", p.screen_text().c_str());
        EXPECT(!p.on_alt(), "the inline shell picker switched to fullscreen mode");
        const int footer_row = p.find_row("show here");
        const std::string footer = footer_row >= 0 ? p.row(footer_row) : "";
        EXPECT(footer.find("zoom") == std::string::npos && footer.find("⌃Z") == std::string::npos,
               "the inline shell picker still advertises zoom: '%s'", footer.c_str());
        EXPECT(p.screen_has("SHELL-LIVE-ABOVE"), "the live shell screen isn't visible above the list");
        EXPECT(p.history_rows() == history_before, "opening the inline shell picker changed terminal scrollback");
        if (std::getenv("ZERO_E2E_DEBUG")) p.dump();
        p.type("\x1b");
        EXPECT(p.until([&] { return !p.screen_has("show here"); }), "esc didn't close the shell picker");
        EXPECT(p.history_rows() == history_before && p.screen_has("SHELL-LIVE-ABOVE"),
               "closing the inline shell picker didn't restore the shell screen and scrollback");
        p.type(kPrefix);
        p.type("d");
        EXPECT(p.until([&] { return p.exited(); }), "detach should end it");
        run_zero({"close", "shell-inline"});
    }

    if (want("inline shell preview above the list follows output from another tab")) {
        section("inline shell preview above the list follows output from another tab");
        Term p({zero_bin(), "open", "shell-live-preview"}, 100, 30);
        EXPECT(p.wait_text("$"), "no prompt");
        p.type(kPrefix);
        p.type("c");
        EXPECT(p.until([&] { return p.bar().find(" 2 ") != std::string::npos; }), "no second tab");
        p.type("for i in 1 2 3 4 5 6 7 8; do printf 'SHELL-STREAM-%s\\n' \"$i\"; sleep 0.25; done\r");
        EXPECT(p.until([&] { return p.screen_has("SHELL-STREAM-1"); }), "the second shell didn't start producing output");
        p.type(kPrefix);
        p.type("l");
        EXPECT(p.until([&] { return !p.screen_has("SHELL-STREAM-1"); }), "the first tab didn't return");
        p.type(kPrefix);
        p.type("b");
        EXPECT(p.until([&] { return p.screen_has("show shell here"); }), "the shell picker didn't open");
        p.type("\x1b[A");  // select the second tab's shell
        EXPECT(p.until([&] { return p.screen_has("SHELL-STREAM-8"); }, 5000),
               "the live preview above the list didn't follow output from the other tab");
        EXPECT(!p.on_alt(), "the inline shell preview switched to fullscreen mode");
        p.type("\x1b");
        EXPECT(p.until([&] { return !p.screen_has("show shell here"); }), "the shell picker didn't close");
        p.type(kPrefix);
        p.type("d");
        EXPECT(p.until([&] { return p.exited(); }), "detach should end it");
        run_zero({"close", "shell-live-preview"});
    }

    if (want("fullscreen map keeps its staged preview without redundant zoom")) {
        section("fullscreen map keeps its staged preview without redundant zoom");
        set_config("general { mode fullscreen }\n");
        Term p({zero_bin(), "open", "fullscreen-map"}, 80, 24);
        EXPECT(p.wait_text("$"), "no prompt");
        p.type("echo FULLSCREEN-STAGED-LIVE\r");
        EXPECT(p.until([&] { return p.screen_has("FULLSCREEN-STAGED-LIVE"); }), "the shell didn't print its marker");
        p.type(kPrefix);
        p.type("s");
        EXPECT(p.until([&] { return p.on_alt() && p.screen_has("New window") && p.screen_has("FULLSCREEN-STAGED-LIVE"); }),
               "fullscreen map didn't stage the live tab behind its menu");
        const int menu_title_row = p.find_row(" windows ");
        const int menu_right_edge = menu_title_row >= 0 ? p.column_of(menu_title_row, "╮") : 0;
        EXPECT(menu_right_edge == 80, "fullscreen map panel stopped at column %d of 80", menu_right_edge);
        EXPECT(p.screen_has("✎") && p.screen_has("✕"), "fullscreen map hid the selected tab's row buttons");
        EXPECT(!p.screen_has("new now") && !p.screen_has("newno"), "the map repeats a meaningless age for a seconds-old tab");
        EXPECT(p.screen_has("c Tab") && p.screen_has("? Keys") && p.screen_has("o Set"),
               "fullscreen map hid the menu action buttons instead of compacting them");
        if (std::getenv("ZERO_E2E_DEBUG")) p.dump();
        EXPECT(!p.screen_has("zoom") && !p.screen_has("flip"), "fullscreen map offered a redundant preview zoom");
        p.type(" ");
        EXPECT(p.until([&] {
            return p.on_alt() && p.screen_has("New window") && p.screen_has("FULLSCREEN-STAGED-LIVE") && !p.screen_has("flip");
        }), "Space should leave the already-full-size fullscreen preview as-is");
        p.type("\x1b[A");  // select the window: its tabs are already staged as live cards
        EXPECT(p.until([&] { return p.screen_has("window · 1 tab") && !p.screen_has("its tabs"); }),
               "fullscreen cards still advertised a second zoom");
        p.type(" ");
        EXPECT(p.until([&] { return p.on_alt() && p.screen_has("New window") && !p.screen_has("flip") && !p.screen_has("zoom"); }),
               "Space should not add another zoom layer in fullscreen mode");
        p.type("\x1b");
        EXPECT(p.until([&] { return !p.screen_has("New window"); }), "esc didn't close the fullscreen map");
        p.type(kPrefix);
        p.type("d");
        EXPECT(p.until([&] { return p.exited(); }), "detach should end it");
        run_zero({"close", "fullscreen-map"});
        set_config("");
    }

    if (want("⌃B , renames and goes back where you were; the prefix from the menu is a command, never typed")) {
        section("⌃B , renames and goes back where you were; the prefix from the menu is a command, never typed");
        Term p({zero_bin(), "open", "menukeys"}, 100, 26);
        EXPECT(p.wait_text("$"), "no prompt");
        // ⌃B , then esc: no menu left behind
        p.type(kPrefix);
        p.type(",");
        EXPECT(p.until([&] { return p.screen_has("empty: automatic"); }), "⌃B , didn't ask for a name");
        p.type("\x1b");
        EXPECT(p.until([&] { return !p.screen_has("New window"); }), "esc from ⌃B , left the menu open");
        // ⌃B , a name ↵: renamed, and the menu's gone
        p.type(kPrefix);
        p.type(",");
        EXPECT(p.until([&] { return p.screen_has("empty: automatic"); }), "⌃B , didn't ask for a name (again)");
        p.type("notes\r");
        EXPECT(p.until([&] { return p.bar().find("notes") != std::string::npos && !p.screen_has("New window"); }),
               "⌃B , ↵ didn't rename and close: '%s'", p.bar().c_str());
        // the menu open, ⌃B o: settings -- the o is a command, not typed at the shell
        p.type(kPrefix);
        p.type("s");
        EXPECT(p.until([&] { return p.screen_has("New window"); }), "no menu");
        p.type(kPrefix);
        p.type("o");
        EXPECT(p.until([&] { return p.screen_has("settings") && p.screen_has("General"); }), "⌃B o from the menu didn't open settings");
        p.type("\x1b");
        EXPECT(p.until([&] { return !p.screen_has("General"); }), "esc didn't close settings");
        p.drain(300);
        p.type("echo CLEAN-$((5*5))\r");
        EXPECT(p.until([&] { return p.screen_has("CLEAN-25"); }), "typing after the menu didn't work:\n%s", p.screen_text().c_str());
        EXPECT(p.find_row("oecho") < 0 && p.find_row("$ o") < 0, "the prefix's key from the menu was typed at the shell:\n%s",
               p.screen_text().c_str());
        p.type(kPrefix);
        p.type("d");
        EXPECT(p.until([&] { return p.exited(); }), "detach should end it");
        run_zero({"close", "menukeys"});
    }

    if (want("inline tab preview zoom uses Ctrl+Z and keeps the menu card")) {
        section("inline tab preview zoom uses Ctrl+Z and keeps the menu card");
        Term p({zero_bin(), "open", "inline-tab-zoom"}, 80, 24);
        EXPECT(p.wait_text("$"), "no prompt");
        p.type("echo INLINE-TAB-ZOOM\r");
        EXPECT(p.until([&] { return p.screen_has("INLINE-TAB-ZOOM"); }), "the shell didn't print its marker");
        p.type(kPrefix);
        p.type("s");
        EXPECT(p.until([&] { return p.screen_has("New window") && p.screen_has("zoom"); }),
               "the inline tab menu didn't offer Ctrl+Z zoom");
        p.type("\x1a");
        EXPECT(p.until([&] { return p.on_alt() && p.screen_has("New window") && p.screen_has("INLINE-TAB-ZOOM"); }),
               "Ctrl+Z didn't zoom the live tab behind its menu card");
        const int header_col = p.column_of(0, "⚡");
        EXPECT(header_col > 0 && header_col < 40, "tab zoom header wasn't centered (col %d)", header_col);
        EXPECT(p.screen_has("✎") && p.screen_has("✕"), "zoom card lost the tab's row controls");
        p.type("\x1a");
        EXPECT(p.until([&] { return !p.on_alt() && p.screen_has("New window"); }), "Ctrl+Z didn't return to the inline menu");
        p.type("\x1b");
        EXPECT(p.until([&] { return !p.screen_has("New window"); }), "esc didn't close the menu");
        p.type(kPrefix);
        p.type("d");
        EXPECT(p.until([&] { return p.exited(); }), "detach should end it");
        run_zero({"close", "inline-tab-zoom"});
    }

    if (want("settings down continues across sections to the final option")) {
        section("settings down continues across sections to the final option");
        Term p({zero_bin(), "open", "settings-down"}, 80, 24);
        EXPECT(p.wait_text("$"), "no prompt");
        p.type(kPrefix);
        p.type("o");
        EXPECT(p.until([&] { return p.screen_has("Mode"); }), "the settings page didn't open");
        for (int i = 0; i < 9; ++i) p.type("\x1b[B");
        EXPECT(p.until([&] { return p.screen_has("New tabs open in"); }),
               "Down stopped at Mouse & scrolling instead of continuing to Tabs");
        for (int i = 0; i < 4; ++i) p.type("\x1b[B");
        EXPECT(p.until([&] { return p.screen_has("desktop notifications for bells"); }),
               "Down stopped before the final Notifications setting");
        p.type("\x1b");
        EXPECT(p.until([&] { return !p.screen_has("Mode"); }), "esc didn't leave the settings page");
        p.type("\x1b");
        EXPECT(p.until([&] { return !p.screen_has("windows"); }), "second esc didn't close the menu");
        p.type(kPrefix);
        p.type("d");
        EXPECT(p.until([&] { return p.exited(); }), "detach should end it");
        run_zero({"close", "settings-down"});
    }

    if (want("fullscreen settings panel fills terminal width")) {
        section("fullscreen settings panel fills terminal width");
        set_config("general { mode fullscreen }\n");
        Term p({zero_bin(), "open", "settings-width"}, 120, 30);
        EXPECT(p.wait_text("$"), "no prompt");
        p.type(kPrefix);
        p.type("o");
        EXPECT(p.until([&] { return p.screen_has("Mode"); }), "the settings page didn't open");
        const int title_row = p.find_row(" settings ");
        const int right_edge = title_row >= 0 ? p.column_of(title_row, "╮") : 0;
        EXPECT(right_edge == 120, "fullscreen settings panel stopped at column %d of 120", right_edge);
        p.resize(80, 24);
        EXPECT(p.until([&] {
            const int row = p.find_row(" settings ");
            return row >= 0 && p.column_of(row, "╮") == 80;
        }), "fullscreen settings panel didn't reflow to the 80-column terminal");
        p.type("\x1b");
        EXPECT(p.until([&] { return !p.screen_has("Mode"); }), "esc didn't leave the settings page");
        p.type("\x1b");
        EXPECT(p.until([&] { return !p.screen_has("windows"); }), "esc didn't close the menu");
        p.type(kPrefix);
        p.type("d");
        EXPECT(p.until([&] { return p.exited(); }), "detach should end it");
        run_zero({"close", "settings-width"});
        set_config("");
    }

    if (want("one shell, two frames: ⌃B b then ⌃V on the shell that's here shows it twice, live in both; ⌃B x closes one view, the shell runs on")) {
        section("one shell, two frames: ⌃B b then ⌃V on the shell that's here shows it twice, live in both; ⌃B x closes one view, the shell runs on");
        Term p({zero_bin(), "open", "twice"}, 100, 30);
        EXPECT(p.wait_text("$"), "no prompt");
        p.type("echo MARK-$((30+1))\r");
        EXPECT(p.until([&] { return p.screen_has("MARK-31"); }), "the shell doesn't type");
        p.type("for i in $(seq 1 50); do echo SHARE-HIST-$i; done\r");
        EXPECT(p.until([&] { return p.screen_has("SHARE-HIST-50"); }), "the shell didn't build scrollback");
        p.drain(300);
        p.type(kPrefix);
        p.type("b");
        EXPECT(p.until([&] { return p.screen_has("show shell here"); }), "⌃B b didn't open the picker");
        p.drain(200);
        p.type("\x1b[A");  // up: wraps to the last row -- the shell that's here
        p.drain(200);
        p.type("\x16");  // ⌃V: below, the same shell
        EXPECT(p.until([&] { return p.on_alt() && p.bar().find("⊞2") != std::string::npos; }), "⌃V on the shell that's here didn't show it twice: '%s'", p.bar().c_str());
        p.drain(300);
        p.type("echo SAME-$((6*7))\r");
        const auto times = [&](std::string_view s) {
            const std::string all = p.screen_text();
            int n = 0;
            for (std::size_t at = all.find(s); at != std::string::npos; at = all.find(s, at + 1)) ++n;
            return n;
        };
        EXPECT(p.until([&] { return times("SAME-42") >= 2; }), "one shell in two frames: its output isn't in both");  // (side by side: both on one row)
        for (int i = 0; i < 2; ++i) {  // make the left mirror smaller than the focused right frame
            p.type(kPrefix);
            p.type("\x1b[1;2D");  // Ctrl+B Shift+Left moves the border left
            p.drain(30);
        }
        p.type("\x1b[<64;5;5M");  // wheel over the smaller left frame
        EXPECT(p.until([&] { return p.screen_has("lines up"); }), "the first wheel didn't open scrollback");
        const std::string first_history = p.screen_text();
        p.type("\x1b[<64;75;5M");  // wheel over the right frame while history is open
        EXPECT(p.until([&] { return p.screen_text() != first_history; }), "the later wheel didn't update the history view");
        p.type("\x1b");  // reveal the live frame titles to verify which frame sizes the shell
        EXPECT(p.until([&] {
                   const std::string top = p.row(0);
                   const auto divider = top.find("┬"), cropped = top.find("cropped");
                   return !p.screen_has("lines up") && divider != top.npos && cropped != top.npos && cropped < divider;
               }),
               "a later wheel didn't transfer sizing to the right frame while history was open:\n%s", p.screen_text().c_str());
        p.drain(300);
        p.type(kPrefix);
        p.type("x");  // one view goes; the shell is still in the other
        EXPECT(p.until([&] { return !p.on_alt() && p.bar().find("⊞") == std::string::npos; }), "⌃B x didn't go back inline");
        p.drain(300);
        p.type("echo AFTER-$((6*8))\r");
        EXPECT(p.until([&] { return p.screen_has("AFTER-48"); }), "closing one view ended the shell");
        run_zero({"close", "twice"});
    }

    if (want("closing asks only when a running shell would end: keep running hides it, ⌃B b shows it again")) {
        section("closing asks only when a running shell would end: keep running hides it, ⌃B b shows it again");
        Term p({zero_bin(), "open", "keeprun"}, 100, 30);
        EXPECT(p.wait_text("$"), "no prompt");
        // a foreground program that isn't the shell: busy
        p.type("awk 'BEGIN{for(i=1;i<9999;i++){print \"TICK-\" i; system(\"sleep 0.7\")}}'\r");
        EXPECT(p.until([&] { return p.screen_has("TICK-2"); }, 8000), "the loop doesn't run");
        p.type(kPrefix);
        p.type("c");
        EXPECT(p.until([&] { return p.bar().find(" 2 ") != std::string::npos; }), "⌃B c made no second tab: '%s'", p.bar().c_str());
        p.drain(250);
        p.type(kPrefix);
        p.type("1");
        EXPECT(p.until([&] { return p.screen_has("TICK-"); }), "⌃B 1 didn't go back");
        p.drain(250);
        p.type(kPrefix);
        p.type("x");
        EXPECT(p.until([&] { return p.screen_has("Keep running"); }), "⌃B x on a busy tab didn't offer Keep running: '%s'", p.bar().c_str());
        p.type("k");
        EXPECT(p.until([&] { return p.bar().find("hidden") != std::string::npos; }), "after k the bar doesn't say hidden: '%s'", p.bar().c_str());
        p.drain(250);
        p.type(kPrefix);
        p.type("b");
        const bool listed = p.until([&] { return p.screen_has("show shell here") && p.screen_has("hidden") && p.screen_has("○"); });
        if (!listed) p.dump();
        EXPECT(listed, "the picker doesn't list the hidden shell");
        EXPECT(!p.screen_has("new now"), "a seconds-old shell shows a meaningless age:\n%s", p.screen_text().c_str());
        p.drain(300);
        p.type("\x1b[A");  // select the hidden shell above the current one
        const auto last_tick = [&] {
            const std::string all = p.screen_text();
            int best = 0;
            for (std::size_t at = all.find("TICK-"); at != std::string::npos; at = all.find("TICK-", at + 1))
                best = std::max(best, std::atoi(all.c_str() + at + 5));
            return best;
        };
        EXPECT(p.until([&] { return last_tick() > 0; }, 5000), "the hidden shell's live preview stayed blank");
        EXPECT(!p.on_alt(), "the inline hidden-shell preview switched to fullscreen mode");
        const int preview_tick = last_tick();
        EXPECT(p.until([&] { return last_tick() > preview_tick; }, 5000), "the hidden shell's live preview stopped updating");
        p.type("\r");
        EXPECT(p.until([&] { return last_tick() > preview_tick; }), "↵ didn't show the hidden shell");
        const int was = last_tick();
        EXPECT(p.until([&] { return last_tick() > was; }), "the kept shell's loop didn't run on (%d)", was);
        run_zero({"close", "keeprun"});
    }

    if (want("frames say what they show: a title over each, ⌃B w labels them 1–9 then a–z, the menu lists every frame and hidden shell")) {
        section("frames say what they show: a title over each, ⌃B w labels them 1–9 then a–z, the menu lists every frame and hidden shell");
        Term p({zero_bin(), "open", "titled"}, 110, 30);
        EXPECT(p.wait_text("$"), "no prompt");
        p.type(kPrefix);
        p.type("|");
        EXPECT(p.until([&] { return p.on_alt() && p.bar().find("⊞2") != std::string::npos; }), "no split");
        p.drain(300);
        // the top row: each frame's key label, the focused one (2) with the keys
        EXPECT(p.until([&] { return p.row(0).find("─ 1 ") != std::string::npos && p.row(0).find("─ 2 ") != std::string::npos; }),
               "no frame titles on the top row: '%s'", p.row(0).c_str());
        // ⌃B w, then esc -- or a key that isn't a label: never mind. The numbers
        // go, and the key after that is typed as usual (it isn't eaten)
        for (const char* never_mind : {"\x1b", "q"}) {
            p.type(kPrefix);
            p.type("w");
            EXPECT(p.until([&] { return p.screen_has("█"); }), "⌃B w drew no numbers");
            p.type(never_mind);
            EXPECT(p.until([&] { return !p.screen_has("█"); }), "⌃B w then '%s': the numbers stayed", never_mind[0] == 0x1b ? "esc" : never_mind);
            p.drain(200);
        }
        p.type("echo STILL-TYPING-$((2*3))\r");
        EXPECT(p.until([&] { return p.screen_has("STILL-TYPING-6"); }), "after ⌃B w and never mind, typing didn't reach the shell");
        // ⌃B w: big labels; 1 moves the keys to the left frame
        p.type(kPrefix);
        p.type("w");
        EXPECT(p.until([&] { return p.bar().find("go to frame") != std::string::npos; }), "⌃B w didn't ask for a frame: '%s'", p.bar().c_str());
        EXPECT(p.until([&] { return p.screen_has("█"); }), "⌃B w drew no numbers");
        p.type("1");
        EXPECT(p.until([&] { return !p.screen_has("█"); }), "the numbers didn't go");
        p.drain(200);
        p.type("echo LEFT-$((6*7))\r");
        EXPECT(p.until([&] { const int r = p.find_row("LEFT-42"); return r >= 0 && p.column_of(r, "LEFT-42") < 50; }), "⌃B w 1 didn't move the keys left");
        // a hidden shell: a new tab, its shell hidden with ⌃B q (a fresh one takes its place)
        p.type(kPrefix);
        p.type("c");
        EXPECT(p.until([&] { return p.bar().find(" 2 ") != std::string::npos; }), "no second tab");
        p.drain(300);
        p.type("sleep 999\r");
        p.drain(300);
        p.type(kPrefix);
        p.type("q");
        EXPECT(p.until([&] { return p.bar().find("hidden") != std::string::npos; }), "⌃B q didn't hide the shell: '%s'", p.bar().c_str());
        p.drain(300);
        // the menu: the split tab's frames under it, the hidden shell under the window
        p.type(kPrefix);
        p.type("s");
        const bool frames_listed = p.until([&] { return p.screen_has("1 hidden shell") && p.screen_has("frame 1") && p.screen_has("frame 2") && p.screen_has("hidden shell"); });
        if (!frames_listed) p.dump();
        EXPECT(frames_listed, "the menu doesn't list the frames and the hidden shell");
        p.type("\x1b");
        p.drain(300);
        p.type(kPrefix);
        p.type("d");
        EXPECT(p.until([&] { return p.exited(); }), "detach should end it");
        run_zero({"close", "titled"});
    }

    if (want("two keys, two jobs: ⌃B b picks a shell for this frame (hidden first, typing filters); ⌃B s is the map, x on a frame row closes it")) {
        section("two keys, two jobs: ⌃B b picks a shell for this frame (hidden first, typing filters); ⌃B s is the map, x on a frame row closes it");
        Term p({zero_bin(), "open", "onelist"}, 110, 30);
        EXPECT(p.wait_text("$"), "no prompt");
        // tab 2: a shell to hide
        p.type(kPrefix);
        p.type("c");
        EXPECT(p.until([&] { return p.bar().find(" 2 ") != std::string::npos; }), "no second tab");
        p.drain(300);
        p.type("echo HID-$((50+5)); sleep 999\r");
        EXPECT(p.until([&] { return p.screen_has("HID-55"); }), "tab 2's shell doesn't run");
        p.type(kPrefix);
        p.type("q");
        EXPECT(p.until([&] { return p.bar().find("hidden") != std::string::npos; }), "⌃B q didn't hide the shell: '%s'", p.bar().c_str());
        p.drain(300);
        // ⌃B b: the picker, this window's shells, the hidden one first; no
        // windows, no tabs as such (that's ⌃B s)
        p.type(kPrefix);
        p.type("b");
        EXPECT(p.until([&] { return p.screen_has("show shell here") && p.screen_has("hidden") && p.screen_has("here"); }),
               "⌃B b didn't show the shell picker");
        if (p.screen_has("New window") || p.screen_has("find anything")) p.dump();
        EXPECT(!p.screen_has("New window") && !p.screen_has("find anything"), "the picker shows the map's rows or buttons");
        p.drain(300);
        // typing filters; backspace back to all
        p.type("zqx");
        EXPECT(p.until([&] { return p.screen_has("no shell matches"); }, 4000), "typing didn't filter");
        p.type("\x7f\x7f\x7f");
        EXPECT(p.until([&] { return p.screen_has("hidden"); }), "backspace didn't bring the list back");
        p.drain(200);
        p.type("\r");
        EXPECT(p.until([&] { return !p.screen_has("show shell here") && p.screen_has("HID-55"); }), "↵ didn't show the hidden shell");
        p.drain(300);
        // split this tab: two frames; the menu's ✕ (x) on frame 2's row closes it
        p.type(kPrefix);
        p.type("|");
        EXPECT(p.until([&] { return p.on_alt() && p.bar().find("⊞2") != std::string::npos; }), "no split");
        p.drain(400);
        p.type(kPrefix);
        p.type("s");
        EXPECT(p.until([&] { return p.screen_has("frame 2"); }), "the menu doesn't list the frames: %s", p.screen_text().c_str());
        p.drain(300);
        // rows: the window, tab 1, tab 2 (selected: here), its frames 1 and 2 -- two down: frame 2
        p.type("\x1b[B");
        p.drain(200);
        p.type("\x1b[B");
        EXPECT(p.until([&] { const int r = p.find_row("frame 2"); return r >= 0 && p.row(r).find("✕") != std::string::npos; }),
               "frame 2's row isn't selected with its ✕");
        p.type("x");
        p.drain(300);
        if (p.screen_has("Keep running")) p.type("y");  // (asked: something would end)
        EXPECT(p.until([&] { return p.bar().find("⊞") == std::string::npos; }, 4000), "x on a frame row didn't close that frame: '%s'", p.bar().c_str());
        p.drain(300);
        p.type("\x1b");
        p.drain(200);
        run_zero({"close", "onelist"});
    }

    if (want("zero inside zero (over ssh): the prefix goes to the inner one, twice is the outer's")) {
        section("zero inside zero (over ssh): the prefix goes to the inner one, twice is the outer's");
        Term o({zero_bin(), "open", "outer"});
        EXPECT(o.wait_text("$"), "no prompt");
        // a stand-in inner zero: says hello, echoes what it gets
        o.type("printf '\\033]7777;zero;on\\033\\\\'; cat -v\r");
        EXPECT(o.until([&] { return o.bar().find("⇄") != std::string::npos && o.bar().find("inner") != std::string::npos; }),
               "the bar should show the tab runs a zero: '%s'", o.bar().c_str());

        o.type(kPrefix);
        o.type("x\r");
        EXPECT(o.until([&] { return o.screen_has("^Bx"); }), "the prefix should have gone to the inner zero");
        EXPECT(o.bar().find("detach") == std::string::npos, "the outer zero shouldn't have armed");
        o.drain(600);
        // a held prefix, then the menu opened by mouse: the prefix goes on to
        // the inner zero now, not later behind the menu's back
        o.type(kPrefix);
        o.click(4, o.bar_row() + 1);  // the ⚡ pill
        EXPECT(o.until([&] { return o.screen_has("windows"); }), "the pill didn't open the menu");
        o.type("\x1b");
        EXPECT(o.until([&] { return !o.screen_has("windows"); }), "esc didn't close the menu");
        o.type("y\r");
        EXPECT(o.until([&] { return o.screen_has("^By"); }), "the held prefix should have reached the inner zero, then y");
        o.drain(600);
        o.type(kPrefix);
        o.type(kPrefix);
        EXPECT(o.until([&] { return o.bar().find("detach") != std::string::npos; }), "prefix twice should arm the outer zero");
        o.type("\x1b");
        EXPECT(o.until([&] { return o.bar().find("detach") == std::string::npos; }), "esc didn't disarm");
        o.drain(200);
        o.type("\x04");  // end cat
        o.drain(200);
        o.type("printf '\\033]7777;zero;off\\033\\\\'\r");
        EXPECT(o.until([&] { return o.bar().find("⇄") == std::string::npos; }), "the inner zero left: the bar should say so");
        if (o.bar().find("⇄") != std::string::npos) o.dump();

        o.type(kPrefix);
        o.type("x");
        o.until([&] { return o.exited(); });
    }

    if (want("zero ssh: the connection drops, zero reconnects by itself, into the tab you were in")) {
        section("zero ssh: the connection drops, zero reconnects by itself, into the tab you were in");
        {
            const std::string bin_dir = std::filesystem::path(zero_bin()).parent_path();
            const char* path = std::getenv("PATH");
            setenv_for_terms = {"ZERO_SSH=" + fake_ssh(), "PATH=" + bin_dir + ":" + (path ? path : "/usr/bin:/bin")};
            Term r({zero_bin(), "ssh", "box", "far"});
            EXPECT(r.wait_text("$"), "no prompt over ssh");
            r.type("echo FAR-AWAY\r");
            EXPECT(r.until([&] { return r.count_rows("FAR-AWAY") >= 2; }), "the remote shell didn't run");
            // open a second tab and stay there: that's the one to come back to
            r.type(kPrefix);
            r.type("c");
            EXPECT(r.until([&] { return r.bar().find("2 ") != std::string::npos; }), "no second tab");
            r.drain(300);
            r.type("echo IN-TAB-TWO\r");
            EXPECT(r.until([&] { return r.count_rows("IN-TAB-TWO") >= 2; }), "tab two didn't run");

            network_down();
            EXPECT(r.until([&] { return r.screen_has("connection lost") || r.screen_has("still unreachable"); }),
                   "no word that the connection dropped");
            EXPECT(!r.mouse_on() && !r.on_alt(), "the dead session's modes were left on the terminal");
            if (std::getenv("ZERO_E2E_DEBUG")) r.dump();
            EXPECT(r.until([&] { return r.screen_has("still unreachable"); }, 6000), "it should keep trying while the network is down");
            EXPECT(([&] { for (int k = 0; k < r.rows(); ++k) if (r.row(k).find("⚡ ") != std::string::npos && r.row(k).find("⌃B") != std::string::npos) return false; return true; })(), "the dead window's bar is still on screen (it looks live, and isn't)");

            network_up();
            r.type("\r");  // ↵: try now
            EXPECT(r.until([&] { return !r.screen_has("esc stop") && r.bar().find("⚡ far") != std::string::npos && r.screen_has("IN-TAB-TWO"); }, 8000),
                   "didn't come back into the same tab: '%s'", r.bar().c_str());
            EXPECT(r.until([&] { return r.bar().find("   2 ") != std::string::npos; }), "the second tab is gone after reconnecting");
            r.type("echo STILL-HERE\r");  // straight away: keys typed as it reconnects mustn't be lost
            EXPECT(r.until([&] { return r.count_rows("STILL-HERE") >= 2; }), "the resumed session doesn't type");
            if (r.count_rows("STILL-HERE") < 2) {
                r.dump();
                if (FILE* f = std::fopen((sock_dir + "/sock.log").c_str(), "r")) {
                    std::string lg;
                    char buf[4096];
                    for (std::size_t k; (k = std::fread(buf, 1, sizeof buf, f)) > 0;) lg.append(buf, k);
                    std::fprintf(stderr, "    server log (tail): %s\n", lg.substr(lg.size() > 2000 ? lg.size() - 2000 : 0).c_str());
                    std::fclose(f);
                }
                std::string raw = r.raw().substr(r.raw().size() > 1500 ? r.raw().size() - 1500 : 0);
                for (auto& ch : raw) if (ch == 0x1b) ch = '~';
                std::fprintf(stderr, "    raw tail: %s\n", raw.c_str());
            }
            if (std::getenv("ZERO_E2E_DEBUG")) r.dump();
            r.type(kPrefix);
            r.type("d");
            EXPECT(r.until([&] { return r.exited(); }), "detach should end zero ssh, not reconnect");

            // `zero ssh` with no host: the machines you've been to
            Term p({zero_bin(), "ssh"});
            EXPECT(p.until([&] { return p.screen_has("where to?") && p.screen_has("box"); }), "no machine picker");
            if (std::getenv("ZERO_E2E_DEBUG")) p.dump();
            p.type("\r");
            EXPECT(p.until([&] { return p.bar().find("⚡ far") != std::string::npos; }, 8000),
                   "picking box didn't resume its window: '%s'", p.bar().c_str());
            p.type(kPrefix);
            p.type("d");
            EXPECT(p.until([&] { return p.exited(); }), "detach should end it");

            // machines are in the menu too: ⌃B s shows ⇄ box; find it, ↵, and you're in its window
            Term h({zero_bin(), "open", "home"}, 140, 40);  // (wide: the drop-down has its preview beside the list)
            EXPECT(h.wait_text("$"), "no local prompt");
            h.type(kPrefix);
            h.type("s");
            EXPECT(h.until([&] { return h.screen_has("⇄ box"); }), "no machine in the menu");
            // asked in the background: box's windows appear under it
            const auto box_row = [&] { const int r = h.find_row("⇄ box"); return r >= 0 ? h.row(r) : std::string{}; };
            EXPECT(h.until([&] { return box_row().find("windows ·") != std::string::npos; }, 6000),
                   "box never answered: '%s'", box_row().c_str());
            EXPECT(h.until([&] { return h.screen_has("╰ ▢ ") || h.screen_has("│ ▢ "); }), "box's windows aren't listed under it");
            {  // select box's window: its tab is a card, with that tab's last lines in it
                const int b = h.find_row("⇄ box");
                int r = -1;
                for (int k = b + 1; b >= 0 && k < h.rows() && r < 0; ++k)
                    if (h.row(k).find("▢ far") != std::string::npos) r = k;
                if (r >= 0) h.type("\x1b[<35;" + std::to_string(h.column_of(r, "far") + 1) + ";" + std::to_string(r + 1) + "M");
                EXPECT(h.until([&] { return h.screen_has("⇄ far") && h.screen_has("@ box") && h.screen_has("FAR-AWAY"); }, 3000),
                       "box's window isn't shown as cards with its screen");
                if (!h.screen_has("⇄ far")) h.dump();
            }
            if (std::getenv("ZERO_E2E_DEBUG")) h.dump();
            h.type("/far");
            EXPECT(h.until([&] { return h.screen_has(" find ") && h.screen_has("on box"); }), "find doesn't offer box's windows");
            {  // click box's "far" in the results
                const int r = h.find_row("on box");
                EXPECT(r >= 0, "no remote far row");
                h.click(h.column_of(r, "far") + 1, r + 1);
            }
            EXPECT(h.until([&] { return h.bar().find("⚡ far") != std::string::npos; }, 8000),
                   "↵ on the machine didn't take you to its window: '%s'", h.bar().c_str());
            h.type(kPrefix);
            h.type("d");
            EXPECT(h.until([&] { return h.exited(); }), "detach should end it");
            std::string ls;
            run_zero({"ls"}, &ls);
            EXPECT(ls.find("home") != std::string::npos, "the local window should still be running:\n%s", ls.c_str());
            setenv_for_terms.clear();
        }
    }

    if (want("a window in the menu shows all its tabs as live cards; a click opens one (fullscreen: the menu is a stage)")) {
        section("a window in the menu shows all its tabs as live cards; a click opens one (fullscreen: the menu is a stage)");
        set_config("general { mode fullscreen }\n");
        Term d({zero_bin(), "open", "cards"}, 120, 36);
        EXPECT(d.wait_text("$"), "no prompt");
        d.type("echo CARD-ONE\r");
        EXPECT(d.wait_text("CARD-ONE"), "no echo");
        for (const char* say : {"echo CARD-TWO\r", "echo CARD-THREE\r"}) {
            d.type(kPrefix);
            d.type("c");
            d.drain(300);
            d.type(say);
            d.drain(200);
        }
        EXPECT(d.until([&] { return d.bar().find("3 ") != std::string::npos; }), "three tabs");
        d.type(kPrefix);
        d.type("s");
        EXPECT(d.until([&] { return d.screen_has("windows"); }), "menu didn't open");
        // up to the window's own row (the tab you're on is selected; its window is above its tabs)
        for (int k = 0; k < 3; ++k) d.type("\x1b[A");
        EXPECT(d.until([&] { return d.screen_has("3 tabs") && d.screen_has("click a tab to open it"); }),
               "selecting the window didn't show its tabs");
        EXPECT(d.until([&] { return d.screen_has("CARD-ONE") && d.screen_has("CARD-TWO") && d.screen_has("CARD-THREE"); }, 3000),
               "not every tab's screen is on its card");
        if (std::getenv("ZERO_E2E_DEBUG")) d.dump();
        // click the first tab's card: it opens
        const int r = d.find_row("CARD-ONE");
        d.click(d.column_of(r, "CARD-ONE") + 1, r + 1);
        EXPECT(d.until([&] { return !d.screen_has("windows"); }), "clicking a card didn't open it");
        EXPECT(d.until([&] { return d.screen_has("CARD-ONE") && !d.screen_has("CARD-THREE"); }), "the card's tab isn't the one shown");
        {  // inline too: ⌃Z on a window zooms its cards across the window; the arrows walk them
            set_config("");
            EXPECT(d.until([&] { return !d.on_alt(); }, 4000), "didn't go back to inline");
            d.drain(300);
            d.type(kPrefix);
            d.type("s");
            EXPECT(d.until([&] { return d.screen_has("windows"); }), "menu didn't open (inline)");
            d.type("\x1b[A");  // up from tab 1 to its window's row
            d.drain(150);
            d.type("\x1a");
            EXPECT(d.until([&] { return d.screen_has("←→↑↓ move") && d.screen_has("CARD-ONE") && d.screen_has("CARD-TWO") &&
                                        d.screen_has("CARD-THREE") && !d.screen_has("windows"); }),
                   "Ctrl+Z on a window didn't zoom its cards across the window");
            if (std::getenv("ZERO_E2E_DEBUG")) d.dump();
            // the card the keys are on is lifted, in the accent: → moves it
            const auto lit_row = [&](const char* name) {  // the frame colour at the card's top-left corner
                const int r = d.find_row(name);
                for (int y = r; y >= 0; --y) {
                    const int c = d.column_of(y, "╭");
                    if (c >= 0 && std::abs(c - d.column_of(r, name)) < 40) return d.fg_at(y, c);
                }
                return 0u;
            };
            const std::uint32_t one0 = lit_row("CARD-ONE");
            d.type("\x1b[C");
            EXPECT(d.until([&] { return lit_row("CARD-ONE") != one0; }, 2000), "→ didn't move to the next card");
            // ⌃Z closer: that tab, full size; esc back to the cards; ↵ opens
            d.type("\x1a");
            EXPECT(d.until([&] { return d.screen_has("⌃Z all tabs") && !d.screen_has("←→↑↓ move"); }),
                   "Ctrl+Z on a card didn't look closer");
            d.type("\x1b");
            EXPECT(d.until([&] { return d.screen_has("←→↑↓ move"); }), "esc didn't go back to the window's cards");
            if (!d.screen_has("←→↑↓ move")) d.dump();
            d.type("\r");
            EXPECT(d.until([&] { return !d.screen_has("←→↑↓ move") && !d.screen_has("windows"); }), "↵ didn't open the card's tab");
            EXPECT(d.until([&] { return d.screen_has("CARD-TWO") && !d.screen_has("CARD-ONE"); }), "↵ opened the wrong tab");
            set_config("general { mode fullscreen }\n");
            EXPECT(d.until([&] { return d.on_alt(); }, 4000), "didn't go back to fullscreen");
            d.drain(300);
        }
        // many tabs: the cards stay readable, the rest are named on a "+N more" card
        for (int k = 0; k < 9; ++k) {
            const std::string want = std::to_string(k + 4) + " ";
            d.type(kPrefix);
            d.type("c");
            d.until([&] { return d.bar().find(want) != std::string::npos; }, 2000);
            d.drain(100);
        }
        EXPECT(d.until([&] { return d.bar().find("12") != std::string::npos || d.bar().find("›") != std::string::npos; }), "12 tabs: '%s'", d.bar().c_str());
        d.type(kPrefix);
        d.type("s");
        EXPECT(d.until([&] { return d.screen_has("windows"); }), "menu didn't open");
        {  // up to the window's own row: ↑ until it shows the window's cards
            d.drain(200);
            if (std::getenv("ZERO_E2E_DEBUG")) d.dump();
            for (int k = 0; k < 14 && !d.screen_has("click a tab to open it"); ++k) {
                const std::string before = d.screen_text();
                d.type("\x1b[A");
                d.until([&] { return d.screen_text() != before; }, 1500);  // (each move redraws: wait for it, slow builds too)
            }
        }
        EXPECT(d.until([&] { return d.screen_has("click a tab to open it") && d.screen_has("╭─ 12  "); }, 6000),
               "12 tabs on a 120×35 terminal: every one should get a card");
        if (!d.screen_has("╭─ 12  ")) d.dump();
        // a smaller terminal: the cards stay readable, the rest are named on a "+N more" card
        d.resize(90, 24);
        EXPECT(d.until([&] { return d.screen_has("click a tab to open it") && d.screen_has(" more"); }, 3000), "12 tabs, small: no '+N more' card");
        if (!d.screen_has(" more")) d.dump();
        d.type("\x1b");
        EXPECT(d.until([&] { return !d.screen_has("windows"); }), "menu didn't close");
        d.type(kPrefix);
        d.type("d");
        EXPECT(d.until([&] { return d.exited(); }), "detach should end it");
        run_zero({"close", "cards"});
        set_config("");
    }

    if (want("the keyboard is never left broken: a program's key modes don't outlive it, a tab, or zero (even killed)")) {
        section("the keyboard is never left broken: a program's key modes don't outlive it, a tab, or zero (even killed)");
        Term k({zero_bin(), "open", "keys"});
        EXPECT(k.wait_text("$"), "no prompt");
        // an editor: the alternate screen, kitty keyboard flags pushed, modifyOtherKeys on -- then killed
        k.type("printf '\\033[?1049h\\033[>11u\\033[>4;2mEDITOR'; sleep 1; kill -9 $$\r");
        EXPECT(k.until([&] { return k.screen_has("EDITOR"); }), "the editor didn't start");
        EXPECT(k.until([&] { return k.kitty_flags() == 11 && k.modify_other_keys() == 2; }),
               "the program should get the keys it asked for (kitty %d, modifyOtherKeys %d)", k.kitty_flags(), k.modify_other_keys());
        EXPECT(k.kitty_depth() == 0, "zero pushed a kitty level onto the terminal (%zu): a program dying would leave it", k.kitty_depth());
        // the shell dies with it, the tab closes: the window's gone and zero with it
        EXPECT(k.until([&] { return k.exited(); }, 6000), "the window should close with its only tab");
        EXPECT(k.kitty_flags() == 0 && k.kitty_depth() == 0, "Esc / ⌃Q would send escape codes after zero (kitty %d, depth %zu)",
               k.kitty_flags(), k.kitty_depth());
        EXPECT(k.modify_other_keys() == 0, "⌃Q would send an escape code after zero (modifyOtherKeys %d)", k.modify_other_keys());

        // two tabs: one asks for kitty keys; switching to the other gives the plain keys back
        Term t({zero_bin(), "open", "keys2"});
        EXPECT(t.wait_text("$"), "no prompt");
        t.type("printf '\\033[>1u\\033[>4;1m'; echo KEYS-ON\r");
        EXPECT(t.until([&] { return t.kitty_flags() == 1 && t.modify_other_keys() == 1; }), "the tab's key modes didn't reach the terminal");
        t.type(kPrefix);
        t.type("c");
        EXPECT(t.until([&] { return t.bar().find("2 ") != std::string::npos; }), "no second tab");
        EXPECT(t.until([&] { return t.kitty_flags() == 0 && t.modify_other_keys() == 0; }),
               "another tab kept the first tab's key modes (kitty %d, modifyOtherKeys %d)", t.kitty_flags(), t.modify_other_keys());
        t.type(kPrefix);
        t.type("p");
        EXPECT(t.until([&] { return t.kitty_flags() == 1 && t.modify_other_keys() == 1; }), "back on the first tab, its key modes didn't come back");
        // zero killed outright (SIGTERM, then a crash): the terminal still gets its keys back
        ::kill(t.pid(), SIGTERM);
        EXPECT(t.until([&] { return t.exited(); }, 4000), "zero didn't leave on SIGTERM");
        EXPECT(t.kitty_flags() == 0 && t.modify_other_keys() == 0 && t.kitty_depth() == 0, "SIGTERM left the key modes on");
        Term c({zero_bin(), "open", "keys2"});
        EXPECT(c.until([&] { return c.screen_has("KEYS-ON"); }), "no window to come back to");
        EXPECT(c.until([&] { return c.kitty_flags() == 1; }), "reattached, the tab's key modes didn't come back");
        ::kill(c.pid(), SIGSEGV);  // (as a crash would)
        EXPECT(c.until([&] { return c.exited(); }, 4000), "zero didn't die of the crash");
        EXPECT(c.kitty_flags() == 0 && c.modify_other_keys() == 0, "a crash left the key modes on (kitty %d, modifyOtherKeys %d)",
               c.kitty_flags(), c.modify_other_keys());
        run_zero({"close", "keys2"});
    }

    if (want("inline is native: images show in the terminal itself, and a flood of output streams at the terminal's pace")) {
        section("inline is native: images show in the terminal itself, and a flood of output streams at the terminal's pace");
        Term k({zero_bin(), "open", "native"});
        EXPECT(k.wait_text("$"), "no prompt");
        // a kitty image (a 1x1 RGB pixel) and a support query, as `kitten icat`
        // sends them: the terminal shows the image, and its answer reaches the
        // program exactly once -- the terminal's, not a second from zero
        k.type("stty -icanon -echo min 0 time 10; printf '\\033_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA\\033\\\\\\033_Ga=T,f=24,s=1,v=1,i=7;/wAA\\033\\\\'; "
               "cat -v; stty sane; echo ANSWERED\r");
        EXPECT(k.until([&] { return k.images() > 0; }), "the image didn't reach the terminal");
        EXPECT(k.until([&] { return k.count_rows("ANSWERED") >= 2; }, 5000), "the program never finished");
        EXPECT(k.count_rows("Gi=31;OK") == 1, "the image query should be answered once, by the terminal (%d answers)", k.count_rows("Gi=31;OK"));
        // a flood: through zero, about as fast as straight into the terminal
        // (timed by the shell itself: the output's written when the pty drains)
        const auto flood = [](Term& t, const char* tag) {
            t.type(std::string("s=$(date +%s%N); seq 1 30000 | sed 's/$/ lorem ipsum dolor sit amet/'; echo ") + tag +
                   "-$(( ($(date +%s%N) - s) / 1000000 ))-MS\r");
            long long ms = -1;
            t.until([&] {
                for (int r = t.rows() - 1; r >= 0; --r) {
                    const std::string row = t.row(r);
                    const auto at = row.find(std::string(tag) + "-");
                    if (at != std::string::npos && row.find("-MS", at) != std::string::npos && row.find("date") == std::string::npos) {
                        ms = std::atoll(row.c_str() + at + std::strlen(tag) + 1);
                        return true;
                    }
                }
                return false;
            }, 30000);
            return ms;
        };
        Term raw({"/bin/bash", "--norc", "--noprofile"});
        EXPECT(raw.wait_text("$"), "no plain shell");
        const auto plain_ms = flood(raw, "PLAIN"), zero_ms = flood(k, "ZERO");
        std::fprintf(stderr, "    30k lines: plain %lld ms, through zero %lld ms\n", static_cast<long long>(plain_ms), static_cast<long long>(zero_ms));
        EXPECT(k.history_has("29999 lorem") || k.screen_has("29999 lorem"), "the flood's end isn't in the terminal");
        EXPECT(k.history_has("15000 lorem"), "the terminal's own scrollback doesn't hold the flood");
        EXPECT(plain_ms >= 0 && zero_ms >= 0, "the flood never finished (plain %lld, zero %lld)", static_cast<long long>(plain_ms),
               static_cast<long long>(zero_ms));
        EXPECT(zero_ms < plain_ms * 3 + 1500, "zero slowed the output down: %lld ms vs %lld ms", static_cast<long long>(zero_ms),
               static_cast<long long>(plain_ms));
        k.type(kPrefix);
        k.type("d");
        EXPECT(k.until([&] { return k.exited(); }), "detach should end it");
        run_zero({"close", "native"});
    }

    if (want("a phone over ssh (40 columns): the bar, the menu, settings and zoom all fit and work")) {
        section("a phone over ssh (40 columns): the bar, the menu, settings and zoom all fit and work");
        Term p({zero_bin(), "open", "phone"}, 40, 20);
        EXPECT(p.wait_text("$"), "no prompt");
        p.type("echo ON-THE-PHONE\r");
        EXPECT(p.until([&] { return p.count_rows("ON-THE-PHONE") >= 2; }), "no echo");
        p.type(kPrefix);
        p.type("c");
        EXPECT(p.until([&] { return p.bar().find("2 ") != std::string::npos; }), "no second tab on a narrow bar: '%s'", p.bar().c_str());
        p.type(kPrefix);
        p.type("s");
        EXPECT(p.until([&] { return p.screen_has("phone") && p.screen_has("╭"); }), "the menu didn't open at 40 columns");
        for (int r = 0; r < p.rows(); ++r)
            EXPECT(p.row(r).size() <= 40 * 4, "row %d overflows", r);  // (bytes: UTF-8)
        if (std::getenv("ZERO_E2E_DEBUG")) p.dump();
        p.type("\x1a");
        EXPECT(p.until([&] { return p.on_alt() && p.screen_has("⌃Z"); }), "Ctrl+Z zoom didn't open at 40 columns");
        p.type("\x1b");
        p.type("\x1b");
        EXPECT(p.until([&] { return !p.screen_has("╭"); }), "esc didn't back all the way out");
        p.type(kPrefix);
        p.type("o");
        EXPECT(p.until([&] { return p.screen_has("Mode") && p.screen_has("inline"); }), "settings didn't open at 40 columns");
        if (std::getenv("ZERO_E2E_DEBUG")) p.dump();
        p.type("\x1b");
        p.type("\x1b");
        EXPECT(p.until([&] { return !p.screen_has("╭"); }), "esc didn't close settings");
        p.type(kPrefix);
        p.type("d");
        EXPECT(p.until([&] { return p.exited(); }), "detach should end it");
        run_zero({"close", "phone"});
    }

    if (want("the menu says what each tab last ran, and how it went")) {
        section("the menu says what each tab last ran, and how it went");
        Term d({zero_bin(), "open", "cmds"});
        EXPECT(d.wait_text("$"), "no prompt");
        // a shell's OSC 133 marks around a command that fails: prompt, typed line, output, exit 2
        d.type("printf '\\033]133;A\\007$ \\033]133;B\\007make deploy\\n\\033]133;C\\007b\\157om\\n\\033]133;D;2\\007'\r");
        EXPECT(d.wait_text("boom"), "command didn't run");
        d.type(kPrefix);
        d.type("s");
        EXPECT(d.until([&] { return d.screen_has("windows"); }), "menu didn't open");
        EXPECT(d.until([&] { return d.screen_has("✗ make deploy"); }), "the failed command isn't on its row");
        if (std::getenv("ZERO_E2E_DEBUG")) d.dump();
        d.type("\x1b");
        EXPECT(d.until([&] { return !d.screen_has("windows"); }), "menu didn't close");
        d.type(kPrefix);
        d.type("d");
        EXPECT(d.until([&] { return d.exited(); }), "detach should end it");
        run_zero({"close", "cmds"});
    }

    if (want("a tab streaming output out of sight spins on the bar, and stops when it does")) {
        section("a tab streaming output out of sight spins on the bar, and stops when it does");
        Term d({zero_bin(), "open", "spin"});
        EXPECT(d.wait_text("$"), "no prompt");
        d.type(kPrefix);
        d.type("c");
        EXPECT(d.until([&] { return d.bar().find("2 ") != std::string::npos; }), "no second tab");
        d.drain(200);
        d.type("i=0; while [ $i -lt 30 ]; do echo tick$i; i=$((i+1)); sleep 0.1; done\r");
        d.type(kPrefix);
        d.type("l");
        const auto spinning = [&] {
            for (const char* f : {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"})
                if (d.bar().find(f) != std::string::npos) return true;
            return false;
        };
        EXPECT(d.until(spinning, 3000), "no spinner on the streaming tab: '%s'", d.bar().c_str());
        EXPECT(d.until([&] { return !spinning(); }, 8000), "the spinner didn't stop: '%s'", d.bar().c_str());
        d.type(kPrefix);
        d.type("d");
        EXPECT(d.until([&] { return d.exited(); }), "detach should end it");
        run_zero({"close", "spin"});
    }

    if (want("the bar is a browser's: a ✓ for a command that finished out of sight, drag to reorder, middle-click to close")) {
        section("the bar is a browser's: a ✓ for a command that finished out of sight, drag to reorder, middle-click to close");
        Term d({zero_bin(), "open", "tabs"});
        EXPECT(d.wait_text("$"), "no prompt");
        d.type(kPrefix);
        d.type("c");
        EXPECT(d.until([&] { return d.bar().find("2 ") != std::string::npos; }), "no second tab");
        d.drain(200);
        // tab 2 runs a command (with OSC 133 marks, as fish/zsh/bash integrations send) that ends after we've left it
        d.type("sleep 1; printf '\\033]133;A\\007$ \\033]133;B\\007\\033]133;C\\007ok\\n\\033]133;D;0\\007'\r");
        d.type(kPrefix);
        d.type("l");
        EXPECT(d.until([&] { return d.bar().find("✓") != std::string::npos; }, 6000), "no ✓ on the tab: '%s'", d.bar().c_str());
        // drag tab 2 (the ✓ one) onto tab 1's place
        const int br = d.bar_row();
        const int c1 = d.column_of(br, "1 "), c2 = d.column_of(br, "2 ");
        EXPECT(c1 > 0 && c2 > c1, "tabs not found: '%s'", d.bar().c_str());
        const std::string row = std::to_string(br + 1);
        const int start = c2 - 1, near = c2 - 3;  // tab 2's left edge; two cells into tab 1
        d.type("\x1b[<0;" + std::to_string(start) + ";" + row + "M");
        d.type("\x1b[<32;" + std::to_string(near) + ";" + row + "M");
        d.drain(50);
        EXPECT(d.bar().find("✓") > d.bar().find("2 "), "a short pointer slip reordered the tab: '%s'", d.bar().c_str());
        d.type("\x1b[<32;" + std::to_string(near - 1) + ";" + row + "M");  // now past the drag threshold
        d.type("\x1b[<32;" + std::to_string(c1 + 1) + ";" + row + "M");
        d.drain(100);
        d.type("\x1b[<0;" + std::to_string(c1 + 1) + ";" + row + "m");
        EXPECT(d.until([&] { const auto bar = d.bar(); return bar.find("✓") != std::string::npos && bar.find("✓") < bar.find("2 "); }),
               "the dragged tab didn't move first: '%s'", d.bar().c_str());
        // middle-click it: gone (nothing runs in it, so no question)
        const int cm = d.column_of(d.bar_row(), "1 ");
        d.type("\x1b[<1;" + std::to_string(cm + 2) + ";" + std::to_string(d.bar_row() + 1) + "M");
        d.type("\x1b[<1;" + std::to_string(cm + 2) + ";" + std::to_string(d.bar_row() + 1) + "m");
        EXPECT(d.until([&] { return d.bar().find("2 ") == std::string::npos && d.bar().find("✓") == std::string::npos; }),
               "middle click didn't close the tab: '%s'", d.bar().c_str());
        if (std::getenv("ZERO_E2E_DEBUG")) d.dump();
        d.type(kPrefix);
        d.type("x");
        d.until([&] { return d.exited(); });
    }

    if (want("direct input: keys go straight to a one-frame tab's shell, in order, across switches, splits and a full input")) {
        // Direct input: a tab of one frame gets its keys straight from the
        // client (the server hands its shell's terminal over). Order is the
        // whole point: nothing may be reordered, whatever happens around it.
        section("direct input: keys go straight to a one-frame tab's shell, in order, across switches, splits and a full input");
        Term d({zero_bin(), "open", "direct"}, 100, 30);
        EXPECT(d.wait_text("$"), "no prompt");
        d.drain(300);
        // typed fast, as one stream: arrives whole and in order
        std::string burst;
        for (int i = 0; i < 40; ++i) burst += static_cast<char>('a' + i % 26);
        d.type("echo ORDER-" + burst + "\r");
        EXPECT(d.until([&] { return d.count_rows("ORDER-" + burst) >= 2; }), "a fast burst of keys didn't arrive in order");
        // a big paste: more than a terminal's input holds at once -- the rest goes through the server, after
        std::string big = "echo ";
        for (int i = 0; i < 400; ++i) big += "x" + std::to_string(i % 10);
        d.type("cat > /dev/null; echo PASTE-DONE\r");
        d.drain(200);
        d.type(big + "\r\x04");
        EXPECT(d.until([&] { return d.screen_has("PASTE-DONE"); }, 6000), "a big paste didn't all arrive");
        {  // a shell that isn't reading: its input fills, the rest goes through the server -- after, never before
            d.type("f=$(mktemp); stty -icanon -echo; sleep 1; head -c 42000 > $f; stty sane; seq -f %05g 0 6999 | cmp - $f && echo SAME-ORDER; rm -f $f\r");
            d.drain(150);
            std::string seq;
            for (int i = 0; i < 7000; ++i) {
                char b[8];
                std::snprintf(b, sizeof b, "%05d\n", i);
                seq += b;
            }
            d.type(seq);
            EXPECT(d.until([&] { return d.screen_has("SAME-ORDER"); }, 15000), "42 KB typed at a shell not reading came out of order, or short");
        }
        // switch away and back, split and join: keys follow the tab shown, every time
        d.type(kPrefix);
        d.type("c");
        EXPECT(d.until([&] { return d.bar().find("2 ") != std::string::npos; }), "no second tab");
        d.drain(200);
        d.type("echo IN-TWO\r");
        EXPECT(d.until([&] { return d.count_rows("IN-TWO") >= 2; }), "keys didn't follow to the new tab");
        {  // the line a switch writes into your scrollback: where you went, in zero's colours, the full width
            d.type(kPrefix);
            d.type("p");
            std::string line;
            EXPECT(d.until([&] {
                       for (std::int64_t a = d.model_top() + d.rows() - 1; a >= 0; --a)
                           if (const auto l = d.line(a); l.starts_with("── ⚡ direct › 1 ") && l.find("(from 2 ") != std::string::npos) return !(line = l).empty();
                       return false;
                   }),
                   "no divider naming the window and tab 1, and why (from tab 2), after switching back");
            EXPECT(line.find(':') != std::string::npos && line.find("── ", 20) != std::string::npos, "the divider: '%s'", line.c_str());
            {  // a second terminal on the window switches: this one follows, and its divider says so
                Term o({zero_bin(), "open", "direct"});  // (the same size: both stream, inline)
                EXPECT(o.wait_text("$"), "no prompt in the second terminal");
                o.drain(200);
                o.type(kPrefix);
                o.type("n");
                std::string moved;
                EXPECT(d.until([&] {
                           for (std::int64_t a = d.model_top() + d.rows() - 1; a >= 0; --a)
                               if (const auto l = d.line(a); l.starts_with("── ⚡ direct › 2 ") && l.find("(switched in another terminal)") != std::string::npos)
                                   return !(moved = l).empty();
                           return false;
                       }),
                       "a switch made in another terminal wasn't followed, or its divider doesn't say so");
                {  // a burst of switches over there: one divider here, where they ended
                    const auto followed = [&] {
                        int n = 0;
                        for (std::int64_t a = 0; a < d.model_top() + d.rows(); ++a) n += d.line(a).find("in another terminal)") != std::string::npos;
                        return n;
                    };
                    d.drain(300);
                    const int before = followed();
                    for (const char* k : {"n", "p", "n"}) {
                        o.type(kPrefix);
                        o.type(k);
                    }
                    EXPECT(d.until([&] { return followed() > before; }), "the burst of switches wasn't followed");
                    if (followed() == before) {
                        std::fprintf(stderr, "    this terminal (bar '%s'):\n", d.bar().c_str());
                        d.dump();
                        std::fprintf(stderr, "    the other (bar '%s'):\n", o.bar().c_str());
                        o.dump();
                    }
                    d.drain(1500);
                    EXPECT(followed() == before + 1, "3 switches in another terminal wrote %d dividers here, not 1", followed() - before);
                }
                o.type(kPrefix);
                o.type("d");
                EXPECT(o.until([&] { return o.exited(); }), "the second terminal didn't detach");
                d.type(kPrefix);
                d.type("p");
                d.drain(300);
            }
            d.type(kPrefix);
            d.type("n");
            EXPECT(d.until([&] { return d.screen_has("IN-TWO"); }), "back to tab 2");
            d.drain(200);
        }
        d.type(kPrefix);
        d.type("|");
        EXPECT(d.until([&] { return d.on_alt() && d.bar().find("⊞2") != std::string::npos; }), "no split");
        d.drain(300);
        d.type(kPrefix);
        d.type("q");
        d.drain(300);
        d.type("echo IN-FRAME\r");
        EXPECT(d.until([&] { const int r = d.find_row("IN-FRAME"); return r >= 0 && d.column_of(r, "IN-FRAME") > 40; }),
               "split, keys didn't go to the new (focused) frame");
        d.type(kPrefix);
        d.type("x");
        EXPECT(d.until([&] { return !d.on_alt(); }), "didn't join");
        d.drain(300);
        d.type("echo AFTER-JOIN\r");
        EXPECT(d.until([&] { return d.count_rows("AFTER-JOIN") >= 2; }), "joined again, keys didn't reach the shell");
        d.type(kPrefix);
        d.type("p");
        EXPECT(d.until([&] { return d.screen_has("ORDER-") || d.screen_has("PASTE-DONE"); }), "back on the first tab");
        d.drain(200);
        d.type("echo BACK-IN-ONE\r");
        EXPECT(d.until([&] { return d.count_rows("BACK-IN-ONE") >= 2; }), "back on the first tab, keys didn't reach its shell");
        if (std::getenv("ZERO_E2E_DEBUG")) d.dump();
        d.type(kPrefix);
        d.type("d");
        EXPECT(d.until([&] { return d.exited(); }), "detach should end it");
        run_zero({"close", "direct"});
    }

    if (want("zero restart-server (an upgrade): the server restarts as this zero, and every window keeps its own running shell")) {
        section("zero restart-server (an upgrade): the server restarts as this zero, and every window keeps its own running shell");
        Term w({zero_bin(), "open", "live"}, 100, 30);
        EXPECT(w.wait_text("$"), "no prompt");
        // things only the same shell still has: a variable, a folder, its pid
        w.type("KEEP_ME=still-here; mkdir -p kept && cd kept; echo PID-$$\r");
        EXPECT(w.until([&] { return w.screen_has("PID-") && w.count_rows("PID-") >= 2; }), "no output");
        const int r0 = w.find_row("PID-") + 1;  // the echo's line, not the command's
        const std::string pid_line = w.row(r0 < w.rows() && w.row(r0).starts_with("PID-") ? r0 : r0 - 1);
        // a second tab, split: its frames come along too
        w.type(kPrefix);
        w.type("c");
        EXPECT(w.until([&] { return w.bar().find("2 ") != std::string::npos; }), "no second tab");
        w.drain(300);
        w.type(kPrefix);
        w.type("|");
        EXPECT(w.until([&] { return w.on_alt() && w.bar().find("⊞2") != std::string::npos; }), "no split");
        w.drain(300);
        w.type(kPrefix);
        w.type("p");
        EXPECT(w.until([&] { return !w.on_alt() && w.screen_has("PID-"); }), "back on the first tab: inline");
        w.drain(300);

        std::string out;
        const std::int64_t hist_before = w.model_top();
        run_zero({"restart-server"}, &out);
        EXPECT(out.find("server restarted") != std::string::npos, "restart-server said: %s", out.c_str());
        // the terminal reattaches by itself, to the same window and tab
        EXPECT(w.until([&] { return w.bar().find("⚡ live") != std::string::npos && w.screen_has("PID-"); }, 8000),
               "the window didn't come back: '%s'", w.bar().c_str());
        w.drain(500);
        // ...in place: nothing said on the way, not a line of the tab again in the
        // terminal's scrollback, and a word on the bar that it happened
        EXPECT(!w.screen_has("[zero]") && !w.history_has("[zero]") && !w.history_has("server stopped"),
               "the restart printed something into the terminal");
        EXPECT(w.model_top() - hist_before <= 1, "the restart pushed %lld lines into the scrollback (the tab again?)",
               static_cast<long long>(w.model_top() - hist_before));
        EXPECT(w.until([&] { return w.bar().find("nothing lost") != std::string::npos; }), "the bar doesn't say it restarted: '%s'", w.bar().c_str());
        w.type("echo VAR=$KEEP_ME DIR=$(basename $PWD) PID-$$\r");
        EXPECT(w.until([&] { return w.screen_has("VAR=still-here DIR=kept " + pid_line); }),
               "not the same shell after the restart (wanted 'VAR=still-here DIR=kept %s')", pid_line.c_str());
        EXPECT(!w.screen_has("a new shell, same folder"), "it started new shells (the crash path), not kept the running ones");
        EXPECT(w.bar().find("2 ") != std::string::npos, "the second tab is gone: '%s'", w.bar().c_str());
        w.type(kPrefix);
        w.type("n");
        EXPECT(w.until([&] { return w.on_alt() && w.bar().find("⊞2") != std::string::npos; }), "the split tab didn't keep its frames");
        if (std::getenv("ZERO_E2E_DEBUG")) w.dump();
        w.type(kPrefix);
        w.type("p");
        EXPECT(w.until([&] { return !w.on_alt() && w.screen_has("PID-"); }), "back on the first tab");
        w.drain(300);

        // keys typed while it restarts aren't lost: they arrive, in order, after
        {
            Term r({zero_bin(), "restart-server"});
            for (const char* k : {"ec", "ho TY", "PED-", "DURING\r"}) {
                w.type(k);
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
            }
            r.until([&] { return r.exited(); }, 8000);
        }
        EXPECT(w.until([&] { return w.count_rows("TYPED-DURING") >= 2; }, 8000), "keys typed during a restart got lost");
        if (w.count_rows("TYPED-DURING") < 2) w.dump();

        // a full-screen program running through a restart: the shell's screen
        // under it comes back too (nothing of what it showed is lost)
        w.type("echo UNDER-THE-PAGER; less /etc/passwd\r");
        EXPECT(w.until([&] { return w.on_alt(); }), "less didn't start");
        w.drain(300);
        run_zero({"restart-server"}, &out);
        EXPECT(w.until([&] { return w.on_alt() && w.bar().find("⚡ live") != std::string::npos; }, 8000), "the pager didn't come back");
        w.drain(400);
        w.type("q");
        EXPECT(w.until([&] { return !w.on_alt() && (w.screen_has("UNDER-THE-PAGER") || w.history_has("UNDER-THE-PAGER")); }),
               "after a restart under a full-screen program, the screen under it was lost");
        w.type(kPrefix);
        w.type("d");
        EXPECT(w.until([&] { return w.exited(); }), "detach should end it");
        run_zero({"close", "live"});
    }

    if (want("bare zero opens the most recently used window from any terminal, after detach and server death")) {
        section("bare zero opens the most recently used window from any terminal, after detach and server death");
        const auto in = [](Term& t, std::string_view win) {
            return t.until([&] { return t.bar().find(std::string("⚡ ") + std::string(win)) != std::string::npos; }, 6000);
        };
        const auto leave = [](Term& t) {
            t.drain(300);
            if (t.screen_has("New window")) {  // (a bare `zero` can offer waiting windows; never mind)
                t.type("\x1b");
                t.until([&] { return !t.screen_has("New window"); }, 2000);
            }
            t.type(kPrefix);
            if (!t.until([&] { return t.bar().find("esc") != std::string::npos; }, 2000)) {
                t.dump();
                return false;
            }
            t.type("d");
            const bool exited = t.until([&] { return t.exited(); });
            if (!exited) t.dump();
            return exited;
        };
        setenv_for_terms = {"WINDOWID=4242"};  // (one terminal window, as X11 terminals name it)
        {
            Term a({zero_bin(), "open", "left-a"});
            EXPECT(a.wait_text("$"), "no prompt in left-a");
            EXPECT(leave(a), "left-a didn't detach");
        }
        setenv_for_terms = {"WINDOWID=5151"};  // another terminal window, used after: the most recent
        {
            Term b({zero_bin(), "open", "left-b"});
            EXPECT(b.wait_text("$"), "no prompt in left-b");
            b.type("echo B-WAS-HERE\r");
            EXPECT(b.until([&] { return b.count_rows("B-WAS-HERE") >= 2; }), "left-b didn't run");
            b.type("sleep 2; printf '\\a'\r");  // (rings once nobody's looking)
            EXPECT(leave(b), "left-b didn't detach");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2800));
        {
            Term e({zero_bin(), "attach"});
            EXPECT(in(e, "left-b"), "a bare `zero` in the second terminal should bring back left-b: '%s'", e.bar().c_str());
            std::string said;
            e.until([&] {
                for (int r = 0; r < e.rows(); ++r)
                    if (const auto row = e.row(r); row.find("resumed left-b") != std::string::npos) said = row;
                return said.find(" ! ") != std::string::npos;
            });
            EXPECT(said.find(" ! ") != std::string::npos, "coming back doesn't say what happened meanwhile (the bell): '%s'", said.c_str());
            EXPECT(said.find("more window") != std::string::npos && !e.screen_has("New window"),
                   "the other-window count should be a notice, not an opened menu: '%s'", said.c_str());
            EXPECT(leave(e), "didn't detach");
        }
        setenv_for_terms = {"WINDOWID=6161"};  // a third terminal, not one that previously showed either window
        {
            Term c({zero_bin(), "attach"});
            EXPECT(in(c, "left-b"), "a bare `zero` in another terminal should open the globally most recently used window, left-b: '%s'", c.bar().c_str());
            c.drain();  // the Term destructor closes this test client; detach is covered elsewhere
        }
        // the server dies: saved windows return, and bare `zero` still picks the latest one
        bool saved = false;
        for (int i = 0; i < 100 && !saved; ++i) {
            std::string st;
            if (FILE* f = std::fopen((sock_dir + "/sock.state").c_str(), "rb")) {
                char buf[65536];
                for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) st.append(buf, n);
                std::fclose(f);
            }
            saved = st.find("x11:5151") != std::string::npos && st.find("x11:4242") != std::string::npos;
            if (!saved) std::this_thread::sleep_for(std::chrono::milliseconds(30));
        }
        EXPECT(saved, "terminal/window state was never saved");
        EXPECT(kill_server_hard(), "couldn't find the server to kill");
        for (int i = 0; i < 100 && kill_server_hard(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        setenv_for_terms = {"WINDOWID=5151"};
        {
            Term d({zero_bin(), "attach"});
            EXPECT(in(d, "left-b"), "after the server died, a bare `zero` in the second terminal should bring back left-b: '%s'", d.bar().c_str());
            EXPECT(d.until([&] { return d.screen_has("B-WAS-HERE") || d.history_has("B-WAS-HERE"); }), "left-b came back without its output");
            EXPECT(leave(d), "didn't detach");
        }
        setenv_for_terms.clear();
        run_zero({"close", "left-a"});
        run_zero({"close", "left-b"});
    }

    if (want("two terminals of different sizes on one window: the one in use sizes the tab, the other mirrors it and says so")) {
        section("two terminals of different sizes on one window: the one in use sizes the tab, the other mirrors it and says so");
        Term big({zero_bin(), "open", "sizes"}, 100, 30);
        EXPECT(big.wait_text("$"), "no prompt");
        big.drain(200);
        Term small({zero_bin(), "open", "sizes"}, 70, 16);
        EXPECT(small.wait_text("$"), "no prompt in the second terminal");
        small.drain(200);
        // the newest terminal is the one in use: the tab has its size; the big one says so
        small.type("stty size\r");
        EXPECT(small.until([&] { return small.screen_has("15 70"); }), "the tab should have the terminal in use's size (15 70)");
        EXPECT(big.until([&] { return big.bar().find("↕ 70×15") != std::string::npos; }),
               "the other terminal's bar doesn't say the tab has another size: '%s'", big.bar().c_str());
        // typing in the big one: it's in use now, the tab takes its size
        big.type("stty size\r");
        EXPECT(big.until([&] { return big.screen_has("29 100"); }), "typing didn't give the tab this terminal's size (29 100)");
        EXPECT(small.until([&] { return small.bar().find("↕ 100×29") != std::string::npos; }),
               "the small terminal's bar doesn't say the tab has the big one's size: '%s'", small.bar().c_str());
        // the small one mirrors the part with the cursor (the prompt), not the top
        big.type("seq 1 40; echo MIRROR-END\r");
        EXPECT(small.until([&] { return small.screen_has("MIRROR-END"); }), "the smaller terminal doesn't show where the cursor is");
        // coming back to the small one (focus) takes the size back -- once it stays:
        // alt-tabbing past it (focus in, out at once) leaves the tab alone
        small.type("\x1b[I");
        small.type("\x1b[O");
        small.drain(900);
        EXPECT(small.bar().find("↕ 100×29") != std::string::npos, "a passing focus took the size: '%s'", small.bar().c_str());
        small.type("\x1b[I");
        EXPECT(small.until([&] { return small.bar().find("↕ ") == std::string::npos; }), "focus didn't take the size back: '%s'", small.bar().c_str());
        small.type("clear; stty size\r");
        EXPECT(small.until([&] { return small.screen_has("15 70"); }), "focus didn't give the tab this terminal's size");
        // a click on the big one's chip: "fit here"
        EXPECT(big.until([&] { return big.bar().find("↕ 70×15") != std::string::npos; }), "no size chip on the big terminal: '%s'", big.bar().c_str());
        if (const int col = big.column_of(big.bar_row(), "↕"); col > 0) big.click(col + 1, big.bar_row() + 1);
        EXPECT(big.until([&] { return big.bar().find("↕ ") == std::string::npos; }), "clicking the chip didn't fit the tab here: '%s'", big.bar().c_str());
        // Scroll on the smaller terminal must take sizing immediately, without a keypress.
        small.type("\x1b[<64;10;5M");
        EXPECT(big.until([&] { return big.bar().find("↕ 70×15") != std::string::npos; }),
               "scrolling on the small terminal didn't transfer sizing to it: '%s'", big.bar().c_str());
        EXPECT(small.until([&] { return small.bar().find("↕ ") == std::string::npos; }),
               "the phone still reports the computer's size after scrolling: '%s'", small.bar().c_str());
        small.type("stty size\r");
        EXPECT(small.until([&] { return small.screen_has("15 70"); }), "scrolling didn't resize the shell to the phone's terminal");
        // the terminal in use leaves: the other one takes the size
        big.type(kPrefix);
        big.type("d");
        EXPECT(big.until([&] { return big.exited(); }), "didn't detach");
        EXPECT(small.until([&] { return small.bar().find("↕ ") == std::string::npos; }), "the size didn't come to the terminal that's left: '%s'", small.bar().c_str());
        small.type("clear; stty size\r");
        EXPECT(small.until([&] { return small.screen_has("15 70"); }), "the tab didn't take the remaining terminal's size");
        small.type(kPrefix);
        small.type("d");
        EXPECT(small.until([&] { return small.exited(); }), "didn't detach");
        run_zero({"close", "sizes"});
    }

    if (!skip("many tabs, much output")) {
        section("the last tab closes and `zero` comes right after: a fresh server answers, never the one going");
        for (int k = 0; k < 20; ++k) {
            run_zero({"new", "-d", "brief", "--", "sh", "-c", "exec sleep 30"});
            run_zero({"close", "brief"});
            std::string out;
            run_zero({"new", "-d", "next", "--", "sh", "-c", "exec sleep 30"}, &out);
            EXPECT(out.find("closed the connection") == std::string::npos && out.find("opened window next") != std::string::npos,
                   "round %d: a `zero` right after the last tab closed was dropped:\n%s", k, out.c_str());
            run_zero({"close", "next"});
        }
    }

    if (!skip("many tabs, much output")) {
        section("many tabs, much output: a keystroke's echo is as fast as with one tab");
        Term a({zero_bin(), "open", "scale"}, 120, 40);
        EXPECT(a.wait_text("$"), "no prompt");
        a.drain(300);
        const auto p50 = [&](int n) {
            std::vector<double> lat;
            for (int i = 0; i < n; ++i) {
                const auto t0 = steady_clock::now();
                a.type(std::string(1, static_cast<char>('a' + i % 26)));
                a.pump(1000);
                lat.push_back(duration<double, std::micro>(steady_clock::now() - t0).count());
            }
            a.type("\x15");
            a.drain(150);
            std::ranges::sort(lat);
            return lat[lat.size() / 2];
        };
        const double one = p50(40);
        // 150 more tabs, each with 3000 lines of history (made in the background)
        for (int k = 0; k < 150; ++k)
            run_zero({"new", "-d", "bulk" + std::to_string(k), "--", "sh", "-c", "seq -f 'line %g of a long build log' 3000; exec sleep 600"});
        a.type("for i in $(seq 1 3000); do echo output-$i; done\r");
        EXPECT(a.until([&] { return a.screen_has("output-3000"); }, 20000), "the loop didn't finish");
        a.drain(2000);  // (saves, list pushes settle)
        const double many = p50(40);
        std::printf("    echo p50: %.0f µs with 1 tab, %.0f µs with 151 busy tabs\n", one, many);
        EXPECT(many < std::max(one * 2.5, one + 400.0), "151 busy tabs slowed a keystroke's echo from %.0f to %.0f µs", one, many);
        a.type(kPrefix);
        a.type("d");
        EXPECT(a.until([&] { return a.exited(); }), "detach should end it");
        run_zero({"close", "scale"});
        for (int k = 0; k < 150; ++k) run_zero({"close", "bulk" + std::to_string(k)});
        // (gone for good before what follows: a server still closing 150 windows is a busy one)
        std::string ls = "bulk";
        for (int i = 0; i < 100 && ls.find("bulk") != std::string::npos; ++i) run_zero({"ls"}, &ls);
        EXPECT(ls.find("bulk") == std::string::npos, "the bulk windows didn't close:\n%s", ls.c_str());
        // ...and saved so (a crash now mustn't bring them back)
        const auto state_has_bulk = [&] {
            std::string st;
            if (FILE* f = std::fopen((sock_dir + "/sock.state").c_str(), "rb")) {
                char buf[65536];
                for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) st.append(buf, n);
                std::fclose(f);
            }
            return st.find("bulk") != std::string::npos;
        };
        for (int i = 0; i < 100 && state_has_bulk(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        EXPECT(!state_has_bulk(), "closed windows are still in the saved state");
    }

    if (want("the server dies (kill -9): `zero` brings every window back, output and folder")) {
        section("the server dies (kill -9): `zero` brings every window back, output and folder");
        {
            Term w({zero_bin(), "open", "keep"});
            EXPECT(w.wait_text("$"), "no prompt");
            w.type("mkdir -p sub && cd sub && echo BEFORE-THE-CRASH\r");
            EXPECT(w.until([&] { return w.count_rows("BEFORE-THE-CRASH") >= 2; }), "the echo didn't run");
            // the server saves within a second of a change; wait for it to
            // have the output and the new folder on disk
            const auto saved = [&] {
                std::string st;
                if (FILE* f = std::fopen((sock_dir + "/sock.state").c_str(), "rb")) {
                    char buf[65536];
                    for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) st.append(buf, n);
                    std::fclose(f);
                }
                return st;
            };
            bool on_disk = false;
            for (int i = 0; i < 100 && !on_disk; ++i) {  // up to 5 s, checked every 50 ms
                const auto st = saved();
                on_disk = st.find("BEFORE-THE-CRASH") != std::string::npos && st.find("/sub") != std::string::npos;
                if (!on_disk) w.pump(50);
            }
            EXPECT(on_disk, "the state was never saved");
            w.type(kPrefix);
            w.type("d");
            w.until([&] { return w.exited(); });
            EXPECT(kill_server_hard(), "couldn't find the server to kill");  // (and it's gone when this returns)
            const std::size_t before_restart = saved().size();

            Term r({zero_bin(), "open", "keep"});
            EXPECT(r.until([&] { return r.screen_has("BEFORE-THE-CRASH") || r.history_has("BEFORE-THE-CRASH"); }),
                   "the window came back without its output (state %zu bytes before the restart, %zu now)", before_restart, saved().size());
            if (!r.screen_has("BEFORE-THE-CRASH") && !r.history_has("BEFORE-THE-CRASH")) {
                r.dump();
                std::filesystem::copy_file(sock_dir + "/sock.state", "e2e-failed-restore.state", std::filesystem::copy_options::overwrite_existing);
                if (FILE* f = std::fopen((sock_dir + "/sock.log").c_str(), "r")) {
                    std::string lg;
                    char buf[4096];
                    for (std::size_t k; (k = std::fread(buf, 1, sizeof buf, f)) > 0;) lg.append(buf, k);
                    std::fprintf(stderr, "    server log (tail): %s\n", lg.substr(lg.size() > 3000 ? lg.size() - 3000 : 0).c_str());
                    std::fclose(f);
                }
            }
            EXPECT(r.until([&] { return r.screen_has("zero restarted"); }), "no note that the shell is new");
            r.type("pwd\r");
            EXPECT(r.until([&] { return r.screen_has("/sub"); }), "the tab came back in another folder");
            if (std::getenv("ZERO_E2E_DEBUG")) r.dump();
            std::string out;
            run_zero({"ls"}, &out);
            EXPECT(out.find("work") != std::string::npos && out.find("keep") != std::string::npos,
                   "every window should be back:\n%s", out.c_str());
            // and while you're attached: the server dies, your terminal comes back by itself
            EXPECT(kill_server_hard(), "couldn't find the server to kill");
            EXPECT(r.until([&] { return r.screen_has("bringing keep back"); }), "no word of the server going");
            EXPECT(r.until([&] { return r.bar().find("⚡ keep") != std::string::npos; }, 8000),
                   "the window didn't come back by itself: '%s'", r.bar().c_str());
            r.type("echo AFTER-RESPAWN\r");
            EXPECT(r.until([&] { return r.count_rows("AFTER-RESPAWN") >= 2; }), "the reopened window doesn't type");
            EXPECT(!r.exited(), "the terminal shouldn't be dropped");
            r.type(kPrefix);
            r.type("d");
            r.until([&] { return r.exited(); });
        }

        section("a reboot (every process gone, shells too): `zero` brings every window back, in its folder, under its output");
        {
            Term w({zero_bin(), "open", "boot"});
            EXPECT(w.wait_text("$"), "no prompt");
            w.type("mkdir -p deep/er && cd deep/er && echo BEFORE-THE-REBOOT\r");
            EXPECT(w.until([&] { return w.count_rows("BEFORE-THE-REBOOT") >= 2; }), "the echo didn't run");
            w.type(kPrefix);
            w.type("c");
            EXPECT(w.until([&] { return w.bar().find("2 ") != std::string::npos; }), "no second tab");
            w.type("echo SECOND-TAB-OUTPUT\r");
            EXPECT(w.until([&] { return w.count_rows("SECOND-TAB-OUTPUT") >= 2; }), "the second tab didn't run");
            w.type("sleep 300\r");  // still running when the power goes
            bool on_disk = false;
            for (int i = 0; i < 200 && !on_disk; ++i) {
                std::string st;
                if (FILE* f = std::fopen((sock_dir + "/sock.state").c_str(), "rb")) {
                    char buf[65536];
                    for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) st.append(buf, n);
                    std::fclose(f);
                }
                on_disk = st.find("SECOND-TAB-OUTPUT") != std::string::npos && st.find("deep/er") != std::string::npos &&
                          st.find(std::string("\x05\0\0\0sleep", 9)) != std::string::npos;  // (what it runs: the program in front)
                if (!on_disk) w.pump(50);
            }
            EXPECT(on_disk, "the state was never saved");
            // the power goes: every process of this zero -- server, shells, the client -- at once
            kill_server_hard(true);
            for (int i = 0; i < 100 && kill_server_hard(true); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            w.until([&] { return w.exited(); }, 3000);

            Term r({zero_bin(), "open", "boot"});
            EXPECT(r.until([&] { return r.screen_has("BEFORE-THE-REBOOT") || r.history_has("BEFORE-THE-REBOOT") ||
                                        r.screen_has("SECOND-TAB-OUTPUT") || r.history_has("SECOND-TAB-OUTPUT"); }, 8000),
                   "after the reboot, the window came back without its output");
            EXPECT(r.until([&] { return r.bar().find("2 ") != std::string::npos; }), "after the reboot, a tab is missing: '%s'", r.bar().c_str());
            // what tab 2 ran waits at its new prompt, typed, not running
            r.type(kPrefix);
            r.type("2");
            EXPECT(r.until([&] {
                       if (!r.screen_has("it was running sleep")) return false;
                       for (int y = 0; y < r.rows(); ++y)
                           if (auto row = r.row(y); row.substr(0, row.find_last_not_of(' ') + 1) == "$ sleep") return true;
                       return false;
                   }, 6000),
                   "after the reboot, tab 2 doesn't offer what it ran (sleep) at its prompt");
            r.type("\x15" "echo NOT-RUN-$?\r");  // ⌃U drops it; the shell answers at once: nothing was running
            EXPECT(r.until([&] { return r.screen_has("NOT-RUN-0"); }), "the offered command ran by itself, or ⌃U didn't drop it");
            if (!r.screen_has("NOT-RUN-0")) r.dump();
            r.type(kPrefix);
            r.type("1");
            r.drain(300);
            r.type("pwd\r");
            EXPECT(r.until([&] { return r.screen_has("deep/er"); }), "after the reboot, the tab came back in another folder");
            r.type(kPrefix);
            r.type("d");
            r.until([&] { return r.exited(); });
            run_zero({"close", "boot"});
        }

        section("two terminals restart the server at the same moment: one server, every window back once");
        {
            std::string before;
            run_zero({"ls"}, &before);
            const auto windows = [](const std::string& ls) {
                int n = 0;
                for (std::size_t at = 0; (at = ls.find(" tab", at)) != std::string::npos; ++at) ++n;
                return n;
            };
            EXPECT(kill_server_hard(), "couldn't find the server to kill");
            for (int i = 0; i < 100 && kill_server_hard(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            // eight at once, as eight reconnecting terminals would
            std::vector<pid_t> racers;
            for (int k = 0; k < 8; ++k) {
                const pid_t p = ::fork();
                if (p == 0) {
                    ::setenv("ZERO_SOCKET", (sock_dir + "/sock").c_str(), 1);
                    ::setenv("HOME", sock_dir.c_str(), 1);
                    ::setenv("SHELL", "/bin/sh", 1);
                    const int dn = ::open("/dev/null", O_RDWR);
                    ::dup2(dn, 0), ::dup2(dn, 1), ::dup2(dn, 2);
                    ::execl(zero_bin().c_str(), zero_bin().c_str(), "server", static_cast<char*>(nullptr));
                    ::_exit(127);
                }
                racers.push_back(p);
            }
            int alive = 0;
            for (int i = 0; i < 100; ++i) {  // the losers leave at once
                alive = 0;
                for (const pid_t p : racers) alive += ::waitpid(p, nullptr, WNOHANG) == 0;
                if (alive <= 1) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            EXPECT(alive == 1, "%d servers kept running on one socket", alive);
            std::string after;
            run_zero({"ls"}, &after);
            EXPECT(windows(after) == windows(before) && windows(before) > 0, "windows before %d, after %d:\n%s", windows(before), windows(after),
                   after.c_str());
        }

        section("zero ls / rename / new -d / close");
        std::string out;
        run_zero({"ls"}, &out);
        EXPECT(out.find("work") != std::string::npos && out.find("keep") != std::string::npos,
               "ls missing the restored windows:\n%s", out.c_str());
        run_zero({"rename", "work", "main2"}, &out);
        run_zero({"ls"}, &out);
        EXPECT(out.find("main2") != std::string::npos, "rename didn't stick:\n%s", out.c_str());
        run_zero({"new", "-d", "bg", "--", "sh", "-c", "echo hi; sleep 30"});
        run_zero({"ls"}, &out);
        EXPECT(out.find("bg") != std::string::npos, "detached new missing:\n%s", out.c_str());

        section("a bare `zero` with windows waiting offers them to resume");
        {
            Term w({zero_bin()});
            EXPECT(w.until([&] { return w.screen_has("windows") && w.screen_has("▢ main2"); }),
                   "no resume picker for the waiting windows");
            if (std::getenv("ZERO_E2E_DEBUG")) w.dump();
            w.type("\x1b");
            EXPECT(w.until([&] { return !w.screen_has("New window"); }), "esc didn't dismiss the picker");
            w.type(kPrefix);
            w.type("d");
            w.until([&] { return w.exited(); });
        }
        run_zero({"close", "bg"});
        run_zero({"ls"}, &out);
        EXPECT(out.find(" bg ") == std::string::npos, "kill didn't remove:\n%s", out.c_str());
        run_zero({"kill-server"});
    }

    {
        std::error_code ec;  // (the server may be removing its socket right now)
        for (int k = 0; k < 5 && std::filesystem::remove_all(sock_dir, ec) == static_cast<std::uintmax_t>(-1); ++k) {}
    }
    const auto ms = duration_cast<milliseconds>(steady_clock::now() - t_start).count();
    std::printf("%s (%lld ms)\n", failures ? "\x1b[31mFAILED\x1b[0m" : "\x1b[32mall e2e checks passed\x1b[0m",
                static_cast<long long>(ms));
    return failures ? 1 : 0;
}
