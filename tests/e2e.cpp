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
#include <fstream>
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
            "ZERO_COPIER=" + sock_dir + "/copier",
            // (the shells are login shells: /etc/profile.d runs. A terminal's
            // integration installed system-wide -- WezTerm's, on Arch -- would add
            // OSC 133 marks of its own to the ones these tests write)
            "WEZTERM_SHELL_SKIP_ALL=1"};
    if (const char* off = std::getenv("ZERO_NO_SHELL_INTEGRATION")) env.push_back(std::string("ZERO_NO_SHELL_INTEGRATION=") + off);
    env.insert(env.end(), extra.begin(), extra.end());
    return env;
}

class Term {
public:
    /// px_w x px_h: one cell in pixels (the window size says it: a terminal that draws pictures says so).
    Term(std::vector<std::string> argv, int cols = 100, int rows = 30, int px_w = 0, int px_h = 0)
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
        ws.ws_xpixel = static_cast<unsigned short>(cols * px_w);
        ws.ws_ypixel = static_cast<unsigned short>(rows * px_h);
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
            bool waits = false;  // (one on a slow link has more to read than it may yet)
            for (Term* t : live())
                if (t == this || !t->exited_) {
                    if (steady_clock::now() < t->next_read_) {
                        waits = true;
                        continue;
                    }
                    ps.push_back({t->fd_.get(), POLLIN, 0});
                    who.push_back(t);
                }
            const auto left = std::max<long long>(0, duration_cast<milliseconds>(until_t - steady_clock::now()).count());
            if (::poll(ps.data(), ps.size(), static_cast<int>(waits ? std::min<long long>(left, 2) : left)) <= 0) {
                if (waits && left > 0) continue;
                return false;
            }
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
        const ssize_t n = ::read(fd_.get(), buf, link_ > 0 ? 512 : sizeof buf);
        if (n <= 0) {
            exited_ = true;
            return false;
        }
        if (link_ > 0) next_read_ = steady_clock::now() + microseconds(static_cast<long long>(n) * 1000000 / link_);
        raw_.append(buf, static_cast<std::size_t>(n));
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
            if (t != self && !t->exited_ && !t->deaf_)
                for (int i = 0; i < 64 && steady_clock::now() >= t->next_read_; ++i) {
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
    /// Is there a cell on the screen holding `base` with exactly `marks` joined to it (a cluster drawn whole)?
    bool has_cluster(char32_t base, std::u32string_view marks) const {
        for (int r = 0; r < model_.screen.size().rows; ++r)
            for (const auto& c : model_.screen.abs_row_cells(model_.screen.viewport_to_abs(r)))
                if (!c.spacer() && c.cp == base && model_.screen.marks_of(c) == marks) return true;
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
            if (row(r).starts_with(" ⚡ ") || row(r).starts_with(" ⌃A ")) return r;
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
    const std::vector<toe::term::Placement>& placements() const { return model_.screen.graphics().placements(); }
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

private:
    toe::term::Model model_;
    Fd fd_;
    pid_t pid_ = -1;
    std::string raw_;
    bool exited_ = false;
    bool deaf_ = false;
    int link_ = 0;
    steady_clock::time_point next_read_{};
    steady_clock::time_point mute_until_{};
    std::string held_;

public:
    /// A terminal that stops reading (a link that hangs), and reads again.
    void deaf(bool on) { deaf_ = on; }
    /// On a slow link: it reads this many bytes a second (0: as they come).
    void link(int bytes_per_s) { link_ = bytes_per_s, next_read_ = {}; }
    /// A slow terminal: replies to queries are held for `ms`, then sent with send_held().
    void mute_replies(int ms) { mute_until_ = steady_clock::now() + milliseconds(ms); }
    void send_held() { type(std::exchange(held_, {})); }
};

constexpr char kPrefix[] = "\x01";

std::string zero_bin() { return ZERO_BIN; }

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

/// Close a window and make sure it's gone: right after a detach the server may
/// not have let go of the terminal yet (a slow machine), and a window left
/// behind would be the one a later section's bare `zero` opens.
void close_window(const std::string& name) {
    for (int i = 0; i < 40; ++i) {
        run_zero({"close", name});
        std::string listed;
        run_zero({"ls"}, &listed);
        bool there = false;
        for (std::size_t at = 0; at < listed.size() && !there;) {
            while (at < listed.size() && std::isspace(static_cast<unsigned char>(listed[at]))) ++at;
            std::size_t end = at;
            while (end < listed.size() && !std::isspace(static_cast<unsigned char>(listed[end]))) ++end;
            there = listed.compare(at, end - at, name) == 0 && end > at;
            at = end;
        }
        if (!there) return;
    }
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
#if defined(__SANITIZE_ADDRESS__)
constexpr auto kSectionLimit = std::chrono::seconds(180);  // (a sanitizer's zero takes 0.1 s to start, and one section starts 300)
#else
constexpr auto kSectionLimit = std::chrono::seconds(45);
#endif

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
                          "ZERO_RECONNECTS", "TERMINFO", "COLORTERM", "KONSOLE_VERSION", "SSH_TTY", "SSH_CLIENT",
                          // (nor is the desktop it runs on: no test reads its clipboard or opens a window on it)
                          "WAYLAND_DISPLAY", "DISPLAY", "WAYLAND_SOCKET"})
        ::unsetenv(v);
    char tmpl[] = "/tmp/zero-e2e-XXXXXX";
    const std::string real_dir = ::mkdtemp(tmpl);
    // HOME (and everything here) is reached through a symlink, the way
    // macOS's /tmp is really /private/tmp: a shell reports the real path, and
    // zero must still know it's home. Every OS runs it that way, not just macOS.
    sock_dir = real_dir + "-home";
    if (::symlink(real_dir.c_str(), sock_dir.c_str()) != 0) sock_dir = real_dir;
    // the tabs' shells start where this runs: here, never in the source tree
    // (sections mkdir and cd as a user would)
    if (::chdir(sock_dir.c_str()) != 0) std::fprintf(stderr, "e2e: can't enter %s\n", sock_dir.c_str());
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
        close_window("keep");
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
        EXPECT(t.until([&] { return t.screen_has("New window"); }), "the menu didn't open");
        t.drain(200);
        t.type("\x1b");
        EXPECT(t.until([&] { return !t.screen_has("New window"); }, 3000), "the menu left itself behind on screen");
        t.drain(200);
        for (int r = t.bar_row() + 1; r < t.rows(); ++r)
            EXPECT(t.row(r).find_first_not_of(' ') == std::string::npos, "row %d under the bar kept the menu: '%s'", r, t.row(r).c_str());
        if (std::getenv("ZERO_E2E_DEBUG")) t.dump();
        t.type(kPrefix);
        t.type("d");
        EXPECT(t.until([&] { return t.exited(); }), "detach should end it");
        close_window("cleared");
    }

    if (want("inline: settings, and switching to fullscreen and back with them open, never hide or wipe what's on screen")) {
        section("inline: settings, and switching to fullscreen and back with them open, never hide or wipe what's on screen");
        Term t({"/bin/sh", "-c", "for i in 1 2 3 4 5 6; do echo mine$i; done; exec " + std::string(zero_bin()) + " open roomy"}, 80, 30);
        // (yours: on screen where it was, or up in the scrollback -- never gone)
        const auto kept = [&](const char* s) { return t.screen_has(s) || t.history_has(s); };
        EXPECT(t.wait_text("$"), "no prompt");
        t.drain(300);
        t.type("echo BACKDROP\r");
        EXPECT(t.until([&] { return t.screen_has("BACKDROP"); }), "no output");
        t.drain(200);
        // the panel needs more rows than the short output leaves: whole, and
        // what was there before zero goes up into the scrollback, not under it
        t.type(kPrefix);
        t.type("o");
        EXPECT(t.until([&] { return t.screen_has("● inline") && t.screen_has("○ fullscreen"); }), "settings didn't open with the Mode choices showing");
        t.drain(200);
        EXPECT(kept("mine1") && kept("mine6"), "settings covered what was there before zero");
        // to fullscreen with the panel open: the tab shows around it at once
        t.type("\x1b[C");
        EXPECT(t.until([&] { return t.on_alt() && t.screen_has("● fullscreen"); }), "didn't switch to fullscreen");
        EXPECT(t.until([&] { return t.screen_has("BACKDROP"); }, 1500), "fullscreen with settings open hid the tab behind a blank screen");
        // and back: inline again, nothing lost
        t.type("\x1b[D");
        EXPECT(t.until([&] { return !t.on_alt() && t.screen_has("● inline"); }), "didn't switch back inline");
        t.type("\x1b");
        EXPECT(t.until([&] { return !t.screen_has("settings"); }), "esc didn't close the settings");
        t.drain(300);
        EXPECT(t.screen_has("BACKDROP"), "the tab's output didn't come back");
        EXPECT(kept("mine1") && kept("mine6"), "switching modes wiped what was there before zero");
        for (int r = t.bar_row() + 1; r < t.rows(); ++r)
            EXPECT(t.row(r).find_first_not_of(' ') == std::string::npos, "row %d under the bar kept the panel: '%s'", r, t.row(r).c_str());
        if (std::getenv("ZERO_E2E_DEBUG")) t.dump();
        t.type(kPrefix);
        t.type("d");
        EXPECT(t.until([&] { return t.exited(); }), "detach should end it");
        close_window("roomy");
        set_config("");
    }

    if (want("inline: a click selects the line you see -- after output, tab switches, resizes, clear, menus; never a line the terminal isn't showing")) {
        section("inline: a click selects the line you see -- after output, tab switches, resizes, clear, menus; never a line the terminal isn't showing");
        Term t({"/bin/sh", "-c", "for i in 1 2 3 4; do echo mine$i; done; exec " + std::string(zero_bin()) + " open picks"}, 90, 26);
        EXPECT(t.wait_text("$"), "no prompt");
        t.drain(300);
        const auto b64 = [](std::string_view s) {
            static constexpr std::string_view tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string out;
            int val = 0, bits = -8;
            for (const char ch : s) {
                const auto p = tbl.find(ch);
                if (p == std::string_view::npos) break;
                val = (val << 6) + static_cast<int>(p);
                bits += 6;
                if (bits >= 0) out += static_cast<char>((val >> bits) & 0xff), bits -= 8;
            }
            return out;
        };
        const auto last_copy = [&] {
            const auto at = t.raw().rfind("\x1b]52;c;");
            if (at == std::string::npos) return std::string{};
            const auto end = t.raw().find_first_of("\x1b\a", at + 7);
            return end == std::string::npos ? std::string{} : b64(std::string_view(t.raw()).substr(at + 7, end - at - 7));
        };
        // double click the word where the terminal shows it: zero must copy that word
        const auto pick = [&](const std::string& word, const char* when) {
            t.drain(250);
            const int r = t.find_row(word);
            EXPECT(r >= 0, "%s: '%s' isn't on screen", when, word.c_str());
            if (r < 0) return;
            const int c = t.column_of(r, word);
            t.clear_raw();
            t.click(c + 1, r + 1);
            t.click(c + 1, r + 1);
            EXPECT(t.until([&] { return !last_copy().empty(); }, 2000), "%s: a double click on row %d copied nothing", when, r);
            EXPECT(last_copy() == word, "%s: clicked '%s' on row %d, zero copied '%s'", when, word.c_str(), r, last_copy().c_str());
            t.type("x\x7f");  // (a key ends the selection)
            t.drain(150);
        };
        t.type("for i in $(seq 10 49); do echo pick$i; done\r");
        EXPECT(t.until([&] { return t.screen_has("pick49"); }), "no output");
        pick("pick40", "after output");
        t.type(kPrefix);
        t.type("c");
        t.drain(400);
        t.type("echo other-tab\r");
        t.drain(300);
        t.type(kPrefix);
        t.type("p");
        EXPECT(t.until([&] { return t.screen_has("pick49"); }), "back to tab 1: its output isn't shown");
        pick("pick47", "after a tab switch and back");
        t.resize(70, 20);
        t.drain(600);
        pick("pick46", "after a resize smaller");
        t.resize(100, 30);
        t.drain(600);
        pick("pick45", "after a resize larger");
        t.type(kPrefix);
        t.type("o");
        EXPECT(t.until([&] { return t.screen_has("settings"); }), "settings didn't open");
        t.type("\x1b");
        EXPECT(t.until([&] { return !t.screen_has("settings"); }), "settings didn't close");
        pick("pick44", "after a menu over the screen");
        t.type("clear; echo pick-after-clear\r");
        EXPECT(t.until([&] { return t.screen_has("pick-after-clear") && !t.screen_has("pick49"); }), "clear didn't clear");
        pick("pick-after-clear", "after clear");
        // The wheel scrolled the terminal's own scrollback, and no key since:
        // its view may be anywhere, and its reports are about what IT shows.
        // zero mustn't select a row of its own: the press goes to the terminal.
        t.type("for i in $(seq 50 79); do echo pick$i; done\r");
        EXPECT(t.until([&] { return t.screen_has("pick79"); }), "no output");
        t.drain(200);
        t.type("\x1b[<64;10;5M");
        EXPECT(t.until([&] { return !t.mouse_on(); }), "the wheel didn't lend the mouse");
        EXPECT(t.until([&] { return t.mouse_on(); }, 2000), "the mouse didn't come back after the wheel");
        t.clear_raw();
        const int r = t.find_row("pick78");
        t.type("\x1b[<0;3;" + std::to_string(r + 1) + "M");  // (the press: the rest would be the terminal's own)
        EXPECT(t.until([&] { return !t.mouse_on(); }, 1000), "a press after scrolling wasn't handed to the terminal");
        t.drain(200);
        EXPECT(t.raw().find("\x1b]52;c;") == std::string::npos, "zero selected a row it can't know the terminal shows: copied '%s'", last_copy().c_str());
        // a key brings the view (and zero's mouse) back: picks are zero's again
        t.type("x\x7f");
        EXPECT(t.until([&] { return t.mouse_on(); }, 1000), "a key didn't give zero the mouse back");
        pick("pick77", "after scrolling, then a key");
        t.type(kPrefix);
        t.type("d");
        EXPECT(t.until([&] { return t.exited(); }), "detach should end it");
        close_window("picks");
    }

    if (want("the map keeps its size and place while you name a new window, rename a tab, or answer a close question")) {
        section("the map keeps its size and place while you name a new window, rename a tab, or answer a close question");
        Term t({zero_bin(), "open", "steady"}, 80, 24);
        EXPECT(t.wait_text("$"), "no prompt");
        t.type(kPrefix);
        t.type("c");
        t.drain(400);
        t.type(kPrefix);
        t.type("s");
        EXPECT(t.until([&] { return t.screen_has("New window"); }), "the map didn't open");
        t.drain(300);
        const auto edges = [&] {
            int bottom = -1;
            for (int r = 0; r < t.rows(); ++r)
                if (t.row(r).starts_with("╰")) bottom = r;  // (the panel's own edge: a card's sits inside it)
            return std::pair{t.find_row("╭─ zero"), bottom};
        };
        const auto open = edges();
        t.type("w");
        EXPECT(t.until([&] { return t.screen_has("a name for the new window"); }), "w didn't ask for the window's name");
        t.type("proj");
        t.drain(300);
        EXPECT(edges() == open, "naming a window moved the map: rows %d-%d became %d-%d", open.first, open.second, edges().first, edges().second);
        t.type("\x1b");
        t.drain(200);
        t.type("\x1b[A");  // up to a tab
        t.type("r");
        EXPECT(t.until([&] { return t.screen_has("· automatic"); }), "r didn't rename the tab");
        EXPECT(edges() == open, "renaming moved the map: rows %d-%d became %d-%d", open.first, open.second, edges().first, edges().second);
        t.type("\x1b");
        t.drain(200);
        t.type("\x1b");
        EXPECT(t.until([&] { return !t.screen_has("New window"); }), "the map didn't close");
        t.type(kPrefix);
        t.type("d");
        EXPECT(t.until([&] { return t.exited(); }), "detach should end it");
        close_window("steady");
    }

    if (want("inline: opening a tab with a huge history replays its newest ~2 MB, says what stayed behind; a plain log replays whole")) {
        section("inline: opening a tab with a huge history replays its newest ~2 MB, says what stayed behind; a plain log replays whole");
        {
            Term w({zero_bin(), "open", "heavy"}, 120, 30);
            EXPECT(w.wait_text("$"), "no prompt");
            // 4000 rows, every cell its own true colour (no two alike: a replay can't
            // merge them): ~16 MB as terminal bytes
            w.type("awk 'BEGIN { for (i = 0; i < 4000; i++) { s = \"\"; for (c = 0; c < 100; c++) s = s sprintf(\"\\033[38;2;%d;%d;9m\\033[48;2;%d;7;%dmx\", (i + c) % 256, c, (i * 3 + c) % 256, c % 256); printf \"%s\\033[0m row-%d\\n\", s, i } }'; echo HEAVY-$((6*7))\r");
            EXPECT(w.until([&] { return w.screen_has("HEAVY-42"); }, 60000), "the heavy output never finished");
            w.type(kPrefix);
            w.type("d");
            EXPECT(w.until([&] { return w.exited(); }), "detach should end it");
        }
        {
            Term o({zero_bin(), "open", "heavy"}, 120, 30);
            EXPECT(o.until([&] { return o.screen_has("HEAVY-42"); }, 10000), "the heavy tab didn't open");
            o.drain(300);
            EXPECT(o.raw().size() < (3u << 20), "opening the heavy tab sent %zu bytes to the terminal (capped at ~2 MB)", o.raw().size());
            EXPECT(o.screen_has("row-3999") || o.history_has("row-3999"), "the newest history didn't come");
            EXPECT(o.history_has("earlier lines of this tab are in zero's history"), "nothing says older history stayed behind");
            o.type(kPrefix);
            o.type("d");
            EXPECT(o.until([&] { return o.exited(); }), "detach should end it");
        }
        {
            Term p({zero_bin(), "open", "plainlog"}, 120, 30);
            EXPECT(p.wait_text("$"), "no prompt");
            p.type("seq 1 3000 | sed 's/^/plain-/'; echo PLAIN-$((6*7))\r");
            EXPECT(p.until([&] { return p.screen_has("PLAIN-42"); }, 20000), "the log never finished");
            p.type(kPrefix);
            p.type("d");
            EXPECT(p.until([&] { return p.exited(); }), "detach should end it");
        }
        {
            Term q({zero_bin(), "open", "plainlog"}, 120, 30);
            EXPECT(q.until([&] { return q.screen_has("PLAIN-42"); }, 10000), "the log tab didn't open");
            q.drain(300);
            EXPECT(q.history_has("plain-1") && !q.history_has("earlier lines of this tab"), "a plain log wasn't replayed whole");
            q.type(kPrefix);
            q.type("d");
            EXPECT(q.until([&] { return q.exited(); }), "detach should end it");
        }
        close_window("heavy");
        close_window("plainlog");
    }

    if (want("bash and zsh tabs say how each command went (✓ ✗), with nothing set up and the user's own startup files intact")) {
        section("bash and zsh tabs say how each command went (✓ ✗), with nothing set up and the user's own startup files intact");
        // the user's own setup: it sets PROMPT_COMMAND outright, and a prompt showing $?
        const auto put = [&](const std::string& f, const std::string& s) { if (FILE* o = std::fopen((sock_dir + "/" + f).c_str(), "w")) { std::fputs(s.c_str(), o); std::fclose(o); } };
        put(".bash_profile", "PS1='b[$?]$ '\nPROMPT_COMMAND='MINE=yes'\n");
        put(".zshrc", "PROMPT='z[%?]$ '\nMINE=yes\n");
        std::vector<std::string> done;
        for (const char* sh : {"/bin/bash", "/usr/bin/bash", "/bin/zsh", "/usr/bin/zsh"}) {
            if (::access(sh, X_OK) != 0) continue;
            std::error_code ec;
            const std::string real = std::filesystem::canonical(sh, ec).string();
            if (std::ranges::find(done, real) != done.end()) continue;  // (/bin and /usr/bin: the same shell)
            done.push_back(real);
            const std::string name = std::string("hooks-") + (std::string_view(sh).ends_with("zsh") ? "zsh" : "bash");
            run_zero({"new", "-d", name, "--", sh, "-l"});
            Term t({zero_bin(), "open", name}, 100, 24);
            EXPECT(t.until([&] { return t.screen_has("[0]$"); }, 8000), "%s: no prompt (or not the user's)", sh);
            t.type("echo MINE=$MINE-$((2*3))\r");
            EXPECT(t.until([&] { return t.screen_has("MINE=yes-6"); }), "%s: the user's own startup file didn't run", sh);
            t.type("(exit 3)\r");
            EXPECT(t.until([&] { return t.screen_has("[3]$"); }), "%s: the prompt doesn't show the command's status any more", sh);
            if (std::string_view(sh).ends_with("bash")) {
                t.type("echo \"${HISTFILE##*/}+$(shopt -q login_shell && echo login)\"\r");
                EXPECT(t.until([&] { return t.screen_has(".bash_history+login"); }), "%s: not the login bash you'd have, with the history you have", sh);
            }
#if !defined(__APPLE__)  // (macOS's bash is 3.2: no PS0, so no mark as a command starts)
            const bool marks_start = true;
#else
            const bool marks_start = std::string_view(sh).ends_with("zsh");
#endif
            // a command that fails while you're on another tab: the bar says ✗
            t.type("sleep 1; false\r");
            t.drain(200);
            t.type(kPrefix);
            t.type("c");
            t.drain(300);
            if (marks_start)
                EXPECT(t.until([&] { return t.bar().find("✗") != std::string::npos; }, 5000), "%s: the bar doesn't say the command failed: '%s'", sh, t.bar().c_str());
            t.type(kPrefix);
            t.type("d");
            EXPECT(t.until([&] { return t.exited(); }), "detach should end it");
            close_window(name);
        }
        std::remove((sock_dir + "/.bash_profile").c_str());
        std::remove((sock_dir + "/.zshrc").c_str());
    }

    if (want("a tab has the environment of the terminal it's in: opened over ssh and come back to at the desk, its shell gets the desk's display")) {
        section("a tab has the environment of the terminal it's in: opened over ssh and come back to at the desk, its shell gets the desk's display");
        for (const char* sh : {"/bin/bash", "/usr/bin/fish"}) {
            if (::access(sh, X_OK) != 0) continue;
#if defined(__APPLE__)
            if (std::string_view(sh) == "/bin/bash") continue;  // (3.2: no hooks)
#endif
            const std::string name = std::string("sit-") + (std::string_view(sh).ends_with("fish") ? "fish" : "bash");
            const auto says = [&](Term& t, const std::string& what, const std::string& answer) {
                t.type("clear; echo \"[" + what + "]\"\r");
                EXPECT(t.until([&] { return t.screen_has(answer); }), "%s: %s isn't %s:\n%s", sh, what.c_str(), answer.c_str(), t.screen_text().c_str());
            };
            const auto leave = [](Term& t) {
                t.type(kPrefix);
                t.type("d");
                EXPECT(t.until([&] { return t.exited(); }), "detach should end it");
            };
            setenv_for_terms = {std::string("SHELL=") + sh, "SSH_TTY=/dev/pts/99", "ZERO_TEST_VALUE=a 'b' c"};
            {
                Term t({zero_bin(), "open", name}, 100, 24);
                EXPECT(t.until([&] { return t.bar().find(name) != std::string::npos; }), "no window");
                t.drain(800);
                says(t, "$SSH_TTY$WAYLAND_DISPLAY", "[/dev/pts/99]");
                says(t, "$ZERO_TEST_VALUE", "[a 'b' c]");
                leave(t);
            }
            setenv_for_terms = {std::string("SHELL=") + sh, "WAYLAND_DISPLAY=wayland-99", "QT_QPA_PLATFORM=wayland;xcb"};
            {
                Term t({zero_bin(), "open", name}, 100, 24);
                EXPECT(t.until([&] { return t.bar().find(name) != std::string::npos; }), "no window");
                t.drain(400);
                says(t, "$SSH_TTY$WAYLAND_DISPLAY+$QT_QPA_PLATFORM", "[wayland-99+wayland;xcb]");
                t.type(kPrefix);
                t.type("c");
                t.drain(800);
                says(t, "$WAYLAND_DISPLAY$ZERO_TEST_VALUE", "[wayland-99]");
                leave(t);
            }
            setenv_for_terms = {};
            close_window(name);
        }
    }

    if (want("every mouse gesture has a key: ⌃A > and ⌃A < move the tab as dragging it does")) {
        section("every mouse gesture has a key: ⌃A > and ⌃A < move the tab as dragging it does");
        Term t({zero_bin(), "open", "moves"}, 100, 20);
        EXPECT(t.wait_text("$"), "no prompt");
        t.type("cd /tmp\r");
        t.drain(300);
        t.type(kPrefix);
        t.type("c");
        t.drain(300);
        t.type("mkdir -p /tmp/zmove && cd /tmp/zmove\r");
        EXPECT(t.until([&] { return t.bar().find("2 zmove") != std::string::npos; }, 4000), "the second tab isn't zmove: '%s'", t.bar().c_str());
        t.type(kPrefix);
        t.type("<");
        EXPECT(t.until([&] { return t.bar().find("1 zmove") != std::string::npos; }), "⌃A < didn't move the tab left: '%s'", t.bar().c_str());
        t.type(kPrefix);
        t.type("<");
        t.drain(300);
        EXPECT(t.bar().find("1 zmove") != std::string::npos, "⌃A < at the left end moved it anyway: '%s'", t.bar().c_str());
        t.type(kPrefix);
        t.type(">");
        EXPECT(t.until([&] { return t.bar().find("2 zmove") != std::string::npos; }), "⌃A > didn't move it back: '%s'", t.bar().c_str());
        t.type(kPrefix);
        t.type("d");
        EXPECT(t.until([&] { return t.exited(); }), "detach should end it");
        close_window("moves");
    }

    if (want("a question about a tab stays on that tab when the list changes under it")) {
        section("a question about a tab stays on that tab when the list changes under it");
        Term t({zero_bin(), "open", "asks"}, 100, 30);
        EXPECT(t.wait_text("$"), "no prompt");
        t.type("mkdir -p /tmp/zkeep /tmp/zask && cd /tmp/zkeep\r");
        EXPECT(t.until([&] { return t.bar().find("1 zkeep") != std::string::npos; }, 4000), "the first tab isn't zkeep: '%s'", t.bar().c_str());
        t.type(kPrefix);
        t.type("c");
        EXPECT(t.until([&] { return t.bar().find(" 2 ") != std::string::npos; }, 4000), "no second tab: '%s'", t.bar().c_str());
        t.drain(300);
        t.type("cd /tmp/zask; sleep 500\r");
        EXPECT(t.until([&] { return t.bar().find("2 zask") != std::string::npos; }, 4000), "the second tab isn't zask: '%s'", t.bar().c_str());
        Term u({zero_bin(), "open", "asks"}, 100, 30);
        EXPECT(u.until([&] { return u.bar().find("2 zask") != std::string::npos; }, 4000), "the other terminal isn't there: '%s'", u.bar().c_str());
        t.type(kPrefix);
        t.type("s");
        EXPECT(t.until([&] { return t.screen_has("New window"); }), "panel not shown");
        t.type("x");
        EXPECT(t.until([&] { return t.screen_has("Close tab zask"); }), "it didn't ask about zask:\n%s", t.screen_text().c_str());
        u.type(kPrefix);
        u.type("<");  // the other terminal moves it: the rows swap
        EXPECT(u.until([&] { return u.bar().find("1 zask") != std::string::npos; }), "it didn't move: '%s'", u.bar().c_str());
        t.drain(400);
        EXPECT(t.screen_has("Close tab zask"), "the question went to another tab's row:\n%s", t.screen_text().c_str());
        t.type("\r");
        EXPECT(u.until([&] { return u.bar().find("zask") == std::string::npos && u.bar().find("1 zkeep") != std::string::npos; }, 5000),
               "↵ didn't close the tab it asked about: '%s'", u.bar().c_str());
        u.type(kPrefix);
        u.type("d");
        EXPECT(u.until([&] { return u.exited(); }), "detach should end it");
        close_window("asks");
    }

    if (want("on a phone (40x20), the keys page scrolls to every key, and says there's more")) {
        section("on a phone (40x20), the keys page scrolls to every key, and says there's more");
        Term t({zero_bin(), "open", "phone"}, 40, 20);
        EXPECT(t.wait_text("$"), "no prompt");
        t.type(kPrefix);
        t.type("?");
        EXPECT(t.until([&] { return t.screen_has("more below"); }), "the keys page doesn't say there's more");
        for (int k = 0; k < 40; ++k) t.type("\x1b[B");
        EXPECT(t.until([&] { return t.screen_has("drag a border to resize") && t.screen_has("more above") && !t.screen_has("more below"); }),
               "↓ didn't reach the end of the page (the mouse help, whole)");
        bool seen = false;
        for (int k = 0; k < 30 && !seen; ++k) {
            t.type("\x1b[A");
            t.drain(30);
            seen = t.screen_has("type ⌃A itself");
        }
        EXPECT(seen, "scrolling back up never showed the last key (⌃A ⌃A)");
        t.type("\x1b");
        EXPECT(t.until([&] { return !t.screen_has("keys & mouse"); }), "esc didn't close the keys");
        t.type(kPrefix);
        t.type("d");
        EXPECT(t.until([&] { return t.exited(); }), "detach should end it");
        close_window("phone");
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
        // ("New window": the map's own. "windows" is on the bar of keys too, before it opens)
        EXPECT(o.until([&] { return o.screen_has("New window") && o.mouse_on(); }), "the menu should hold the mouse (on=%d): %s", o.mouse_on(), o.screen_text().c_str());
        int row = -1;
        for (int r = 0; r < o.rows(); ++r) {
            const std::string line = o.row(r);
            if (line.find(" 2   ") != std::string::npos && line.find("⚡") == std::string::npos) { row = r; break; }  // (tab 2's keycap)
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
        close_window("native");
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
        EXPECT(o.until([&] { return o.screen_has("New window") && o.mouse_on() && !o.mouse_passive(); }), "the menu should hold the mouse fully");
        o.type("\x1b");
        EXPECT(o.until([&] { return !o.screen_has("windows") && o.mouse_passive(); }), "after the menu, passive again");
        o.type(kPrefix);
        o.type("d");
        EXPECT(o.until([&] { return o.exited(); }), "detach should end it");
        EXPECT(!o.mouse_on() && !o.mouse_passive(), "leaving should turn passive tracking off");
        close_window("passive");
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
        close_window("late");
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
        close_window("console");
    }

    if (want("Mouse = terminal: the terminal keeps the mouse while zero is idle; zero takes it only while it's used")) {
        section("Mouse = terminal: the terminal keeps the mouse while zero is idle; zero takes it only while it's used");
        set_config("mouse { owner terminal }\n");
        Term o({zero_bin(), "open", "native2"});
        EXPECT(o.wait_text("$"), "no prompt");
        o.drain(400);
        EXPECT(!o.mouse_on(), "Mouse = terminal: zero shouldn't hold the mouse idle");
        o.type(kPrefix);
        EXPECT(o.until([&] { return o.mouse_on(); }), "⌃A should take the mouse (the keys on the bar are clickable)");
        o.type("\x1b");
        EXPECT(o.until([&] { return !o.mouse_on(); }), "esc should give the mouse back to the terminal");
        o.type(kPrefix);
        o.type("d");
        EXPECT(o.until([&] { return o.exited(); }), "detach should end it");
        close_window("native2");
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

        section("idle mouse: hover lights a tab, the ⌃A chip opens the menu, ＋ asks for a name");
        {
            const int br = a.bar_row();
            const int col = a.column_of(br, "⌃A");
            EXPECT(col > 0, "no ⌃A menu chip: '%s'", a.bar().c_str());
            a.type("\x1b[<35;" + std::to_string(col + 1) + ";" + std::to_string(br + 1) + "M");  // motion over it
            a.drain(100);
            a.click(col + 1, br + 1);
            EXPECT(a.until([&] { return a.screen_has("windows"); }), "clicking ⌃A menu didn't open the panel");
            a.type("\x1b");
            EXPECT(a.until([&] { return !a.screen_has("windows"); }), "panel didn't close");
            a.drain();
        }

        section("⌃A never leaks to the program: split across reads, kitty, modifyOtherKeys");
        {
            // each form, then Esc; the shell must see none of it
            // (a lone ESC then the rest 80 ms later is indistinguishable from
            // pressing Esc and typing: terminals never split there)
            const char* forms[][2] = {{"\x1b[97", ";5u"},        // kitty, split mid-sequence
                                      {"\x1b[27;5", ";97~"},     // modifyOtherKeys, split
                                      {"\x1b[27;5;97~", ""},     // modifyOtherKeys (vim/neovim)
                                      {"\x1b[97;5:1u", ""}};    // kitty with an event type
            for (const auto& f : forms) {
                a.type(f[0]);
                if (*f[1]) {
                    a.drain(80);  // a separate read on zero's side (as over a slow link)
                    a.type(f[1]);
                }
                EXPECT(a.until([&] { return a.bar().find("detach") != std::string::npos; }),
                       "⌃A form %zu didn't arm the bar: '%s'", static_cast<std::size_t>(&f - forms), a.bar().c_str());
                a.type("\x1b");
                EXPECT(a.until([&] { return a.bar().find("⚡ work") != std::string::npos; }), "esc didn't disarm");
            }
            a.drain(200);
            EXPECT(!a.screen_has("97") && !a.screen_has("5u") && !a.screen_has("[27"), "part of ⌃A reached the shell");
            if (a.screen_has("97") || a.screen_has("5u")) a.dump();
        }

        section("⌃A alone turns the bar into clickable keys");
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
            // a program that rewrites the selected row as it goes (a spinner, a streamed answer): the selection stays on it
            a.type("printf 'SEL-aaaa\\n'; sleep 1.2; printf '\\033[1A\\rSEL-bbbb\\n'; echo REWROTE\r");
            a.drain(100);
            int rs = -1;
            for (int k = 0; k < a.rows(); ++k)
                if (a.row(k).starts_with("SEL-aaaa")) rs = k;
            EXPECT(rs >= 0, "no line to select");
            if (rs >= 0) {
                a.click(3, rs + 1);
                a.click(3, rs + 1);
                a.drain(150);
                EXPECT(lit(rs, 2), "double click didn't select the word");
                EXPECT(a.until([&] { return a.row(rs).starts_with("SEL-bbbb"); }, 4000), "the program didn't rewrite the line");
                a.drain(200);
                EXPECT(lit(rs, 2), "the selection ended when the text under it changed");
            }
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
            EXPECT(a.until([&] { return a.screen_has("windows") && a.find_row(" windows ") > bar0; }), "panel not shown under the bar");
            if (std::getenv("ZERO_E2E_DEBUG")) a.dump();
            EXPECT(a.bar_row() == bar0, "inline, the bar stays put under the prompt (%d, was %d)", a.bar_row(), bar0);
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
        {  // (the dividers zero writes there say "── ⚡ work › 1 …": the bar is the line with its ⌃A)
            bool leaked = false;
            for (std::int64_t k = 0; k < a.model_top(); ++k)
                leaked = leaked || (a.line(k).find("⚡ work") != std::string::npos && a.line(k).find("⌃A") != std::string::npos);
            EXPECT(!leaked, "the bar leaked into scrollback");
        }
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
        b.type("echo SECOND-TAB; for i in 1 2 3 4 5; do echo second-$i; done\r");
        EXPECT(b.wait_text("second-5"), "second tab didn't echo");
        EXPECT(b.history_has("line10"), "switching tabs wiped the terminal's scrollback");
        EXPECT(!b.screen_has("line250"), "the first tab's screen is still showing");
        b.type(kPrefix);
        b.type("l");
        EXPECT(b.until([&] { return b.bar_row() > 0 && !b.screen_has("SECOND-TAB"); }), "switch back didn't show the first tab");
        b.drain();
        EXPECT(b.history_has("line10") && b.history_has("SECOND-TAB"), "the scrollback should hold both, in the order you saw them");
        for (int i = 1; i <= 5; ++i) EXPECT(b.history_has("second-" + std::to_string(i)), "the tab you left lost its line second-%d to the one shown over it", i);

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
        EXPECT(b.until([&] { return b.screen_has("New window") && b.screen_has("2 tabs") && b.screen_has("windows"); }),
               "panel missing its window and tabs:\n%s", b.screen_text().c_str());
        if (std::getenv("ZERO_E2E_DEBUG")) b.dump();
        EXPECT(!b.on_alt(), "the panel must be inline, not on the alternate screen");
        EXPECT(b.mouse_on(), "the panel should take the mouse while open");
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
        EXPECT(b.until([&] { return b.screen_has("New window"); }), "panel not shown");  // (the keys' strip says "windows" too)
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
        EXPECT(b.until([&] { return b.screen_has("New window"); }), "panel not shown");  // (the keys' strip says "windows" too)
        {
            // a tab row in the panel: click tab 1 of this window
            int r = -1, col = 0;
            const auto tab1 = [&](int y) { return b.row(y).starts_with("│    1   ") || b.row(y).starts_with("│▌   1   "); };
            b.until([&] { for (int y = 0; y < b.rows(); ++y) if (tab1(y)) return true; return false; });
            for (int y = 0; y < b.rows() - 1 && r < 0; ++y)
                if (tab1(y)) { r = y; col = 8; }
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
        EXPECT(b.until([&] { return b.screen_has("New window"); }), "panel not shown");  // (the keys' strip says "windows" too)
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
            const bool opened = c.until([&] { return c.bar().find("⚡ work") != std::string::npos; });
            std::string listed;
            if (!opened) run_zero({"ls"}, &listed);
            EXPECT(opened, "bare `zero` in another terminal should open the latest window, work: '%s'\nwindows:\n%s", c.bar().c_str(),
                   listed.c_str());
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
            EXPECT(b.until([&] { return b.screen_has("Position") && !b.screen_has("Prefix key"); }), "clicking a section didn't show its page");
            b.type("l");
            EXPECT(b.until([&] { return b.screen_has("Position: bottom · saved"); }), "→ didn't change the selected setting");
            {
                const int rr = b.find_row("↺ inline");
                b.click(b.column_of(rr, "↺ inline") + 1, rr + 1);
            }
            EXPECT(b.until([&] { return b.screen_has("Position: inline · saved"); }), "setting reset failed");
            if (std::getenv("ZERO_E2E_DEBUG")) b.dump();
            // the position: click "bottom"
            int cr = -1;
            for (int y = b.find_row("Position") + 1; y < b.rows() && cr < 0; ++y)
                if (b.row(y).find(" bottom ") != std::string::npos) cr = y;
            const int col = cr >= 0 ? b.column_of(cr, " bottom ") : -1;
            EXPECT(col > 0, "no position choices");
            b.click(col + 1, cr + 1);
            EXPECT(b.until([&] { return b.screen_has("Position: bottom · saved"); }), "change not confirmed");
            const std::string conf = read_config();
            EXPECT(conf.find("position bottom") != std::string::npos, "settings file not written:\n%s", conf.c_str());
            EXPECT(conf.find("# Position: inline | bottom") != std::string::npos, "the file doesn't say what each setting can be:\n%s", conf.c_str());
            // changed: it says so, in the sidebar too, and ↺ puts the default back
            EXPECT(b.until([&] { return b.screen_has("↺ inline") && b.screen_has("●1"); }), "a changed setting isn't marked, with a way back");
            {
                const int rr = b.find_row("↺ inline");
                b.click(b.column_of(rr, "↺ inline") + 1, rr + 1);
            }
            EXPECT(b.until([&] { return b.screen_has("Position: inline · saved") && !b.screen_has("↺ inline"); }), "↺ didn't put the default back");
            b.type("l");  // and bottom again, by key
            EXPECT(b.until([&] { return b.screen_has("Position: bottom · saved"); }), "→ didn't change the setting");
            // ⇥ walks the sections: two on from the tab bar's, the tabs'
            for (int k = 0; k < 2; ++k) {
                b.type("\t");
                b.drain(40);
            }
            EXPECT(b.until([&] { return b.screen_has("Closing a tab") && b.screen_has("New tabs open in"); }), "⇥ didn't go to the next sections");
            if (std::getenv("ZERO_E2E_DEBUG")) b.dump();
            b.type("\x1b");  // back to windows
            EXPECT(b.until([&] { return b.screen_has("New window"); }), "esc didn't go back to the windows list");
            b.type("\x1b");
            b.drain();
            EXPECT(b.until([&] { const auto r = b.row(b.rows() - 1); return r.starts_with(" ⚡ ") || r.starts_with(" ⌃A "); }),
                   "the bar didn't move to the bottom row: '%s'", b.bar().c_str());
        }

        section("find anything: / then type a setting, a window, an action");
        {
            b.type(kPrefix);
            b.type("/");
            EXPECT(b.until([&] { return b.screen_has(" find ") && b.screen_has("New tab"); }), "⌃A / didn't open find");
            b.type("position inline");
            EXPECT(b.until([&] { return b.screen_has("Position: inline"); }), "no setting result for 'position inline'");
            if (std::getenv("ZERO_E2E_DEBUG")) b.dump();
            b.type("\r");
            EXPECT(b.until([&] { return b.screen_has("Position: inline · saved"); }), "↵ didn't apply the setting");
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
            // ⌃A / and esc: back where you were -- not left in the map (Law 4.1)
            b.type(kPrefix);
            b.type("/");
            EXPECT(b.until([&] { return b.screen_has(" find "); }), "find didn't open a third time");
            b.type("zz");
            b.drain(200);
            b.type("\x1b");
            EXPECT(b.until([&] { return !b.screen_has("New window") && !b.screen_has(" find "); }), "esc from ⌃A / left the map open");
            b.drain();
        }

        section("keys panel");
        b.type(kPrefix);
        b.type("?");
        EXPECT(b.until([&] { return b.screen_has("every window") && b.screen_has("esc  back"); }), "keys not shown");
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
            Term n({zero_bin(), "open", "narrow"}, 58, 30);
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
            // resizing with the menu open keeps it open, laid out for the new width
            n.resize(110, 30);
            EXPECT(n.until([&] { return n.screen_has("windows") && n.screen_has("New window"); }),
                   "after a resize the menu should still be open");
            n.drain(150);
            {  // one panel: its bottom edge once (rows starting ╰─, not the preview card's, which sits inside it at │)
                int edges = 0;
                for (int r = 0; r < n.rows(); ++r) edges += n.row(r).starts_with("╰─");
                EXPECT(edges == 1, "pieces of the old panel left on screen after the resize (%d bottom edges)", edges);
            }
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
        {  // the terminal changes size: still reading, on the same text
            f.drain(200);
            const std::string was = f.row(5);
            EXPECT(was.starts_with("hist"), "no line of the history on row 5: '%s'", was.c_str());
            const auto on_it = [&] {
                for (int r = 0; r < f.rows() - 1; ++r)
                    if (f.row(r) == was) return true;
                return false;
            };
            f.resize(80, 30);
            EXPECT(f.until([&] { return f.screen_has("lines up") && on_it() && f.bar().find("⚡") != std::string::npos; }), "narrower, the view left its text (%s):\n%s", was.c_str(), f.screen_text().c_str());
            f.drain(200);
            f.resize(100, 30);
            EXPECT(f.until([&] { return f.screen_has("lines up") && on_it() && f.bar_row() == f.rows() - 1; }), "back at its size, the view left its text (%s):\n%s", was.c_str(), f.screen_text().c_str());
            f.drain(200);
            EXPECT(f.screen_has("lines up") && on_it(), "it went back to the live screen by itself:\n%s", f.screen_text().c_str());
        }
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
        // ⌃A h from live: straight into a search
        f.type(kPrefix);
        f.type("h");
        f.type("hist7");
        EXPECT(f.until([&] { return f.screen_has("/ hist7") && lit("hist79", 0xfab387); }), "⌃A h didn't search");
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

    if (want("in kitty and WezTerm too, the wheel is the terminal's own scrollback: nothing to set up, nothing of theirs touched")) {
        section("in kitty and WezTerm too, the wheel is the terminal's own scrollback: nothing to set up, nothing of theirs touched");
        for (const char* term : {"TERM=xterm-kitty", "TERM_PROGRAM=WezTerm"}) {
            setenv_for_terms = {term};
            Term k({zero_bin(), "open", "kit"});
            setenv_for_terms.clear();
            EXPECT(k.wait_text("$"), "no prompt (%s)", term);
            k.type("for i in $(seq 1 80); do echo kit$i; done\r");
            EXPECT(k.until([&] { return k.screen_has("kit80"); }), "no output (%s)", term);
            k.drain(300);
            k.clear_raw();
            k.type("\x1b[<64;10;5M");  // wheel up: lent, as on every terminal
            EXPECT(k.until([&] { return !k.mouse_on(); }), "%s: the wheel didn't hand the mouse to the terminal", term);
            EXPECT(k.raw().find("kitty-cmd") == std::string::npos && k.raw().find("SetUserVar") == std::string::npos,
                   "%s: zero sent the terminal a command of its own", term);
            k.type(" \x7f");  // a key: the mouse is back
            EXPECT(k.until([&] { return k.mouse_on(); }), "%s: typing didn't take the mouse back", term);
            k.drain(200);
            const int r = k.find_row("kit80");  // and clicks are clicks: a double click copies
            k.click(3, r + 1);
            k.click(3, r + 1);
            EXPECT(k.until([&] { return k.raw().find("\x1b]52;c;") != std::string::npos; }), "%s: after the wheel, clicks don't select", term);
            k.type(kPrefix);
            k.type("o");
            EXPECT(k.until([&] { return k.screen_has("Prefix key"); }), "%s: no settings page", term);
            for (int t = 0; t < 3; ++t) k.type("\t");
            k.drain(300);
            EXPECT(!k.screen_has("Set up"), "%s: settings still offers to set the terminal up", term);
            k.type(std::string("\x1b") + kPrefix + "d");  // esc ⌃A d, typed fast: both keys count
            EXPECT(k.until([&] { return k.exited(); }), "%s: esc ⌃A d (fast) didn't detach", term);
            EXPECT(!std::filesystem::exists(sock_dir + "/.config/kitty/kitty.conf") && !std::filesystem::exists(sock_dir + "/.wezterm.lua") &&
                       !std::filesystem::exists(sock_dir + "/.config/wezterm/wezterm.lua"),
                   "zero wrote a terminal's config");
            close_window("kit");
        }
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
        close_window("tour");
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
        close_window("focus");
    }

    if (want("the prefix ⌃], as Settings offers it: pressed twice it's typed, and a file with it bare still reads")) {
        section("the prefix ⌃], as Settings offers it: pressed twice it's typed, and a file with it bare still reads");
        set_config("general {\n  prefix ]\n}\nbar {\n  position bottom\n}\n");
        Term b({zero_bin(), "open", "bracket"});
        EXPECT(b.wait_text("$"), "no prompt");
        EXPECT(b.until([&] { return b.bar_row() == b.rows() - 1 && b.bar().find("⌃]") != std::string::npos; }), "the file's settings aren't in use: '%s'", b.bar().c_str());
        b.type("cat -v\r");
        b.drain(300);
        b.type("\x1d");
        EXPECT(b.until([&] { return b.bar().find("detach") != std::string::npos; }), "⌃] didn't arm: '%s'", b.bar().c_str());
        b.type("\x1d");
        EXPECT(b.until([&] { return b.bar().find("detach") == std::string::npos; }), "⌃] twice opened something: '%s'", b.bar().c_str());
        b.type("x\r");
        EXPECT(b.until([&] { return b.screen_has("^]x"); }), "⌃] twice should type one");
        b.type("\x04");
        b.drain(200);
        b.type("\x1d");
        b.type("d");
        EXPECT(b.until([&] { return b.exited(); }), "detach should end it");
        close_window("bracket");
        set_config("");
    }

    if (want("zero.vibe: saved from an editor, applied at once; a mistake is named and the rest still applies")) {
        section("zero.vibe: saved from an editor, applied at once; a mistake is named and the rest still applies");
        Term c({zero_bin(), "open", "cfg"});
        EXPECT(c.wait_text("$"), "no prompt");
        c.drain(300);
        set_config("bar {\n  position bottom   # the tab bar on the last row\n}\n");
        EXPECT(c.until([&] { return c.bar_row() == c.rows() - 1 && c.bar().find("applied") != std::string::npos; }, 4000),
               "saving zero.vibe didn't apply: '%s'", c.bar().c_str());
        set_config("bar { position inline\n");  // broken
        EXPECT(c.until([&] { return c.bar().find("kept as it was") != std::string::npos; }, 4000), "a broken file wasn't reported: '%s'", c.bar().c_str());
        set_config("bar { colour red position bottom }\n");
        EXPECT(c.until([&] { return c.bar().find("no such setting") != std::string::npos; }, 4000),
               "an unknown key wasn't named: '%s'", c.bar().c_str());
        c.type(kPrefix);
        c.type("o");
        EXPECT(c.until([&] { return c.screen_has("settings"); }), "settings didn't open");
        c.type("G");  // the last one: Notifications
        c.drain(200);
        set_config("bar { position bottom }\nlook { accent teal }\n");
        c.type("l");  // at once: before the file is next looked at
        EXPECT(c.until([&] { return read_config().find("\n  desktop off") != std::string::npos; }, 4000), "the menu didn't write the setting: %s", read_config().c_str());
        EXPECT(read_config().find("\n  accent teal") != std::string::npos, "a change in the menu undid one just saved from an editor: %s", read_config().c_str());
        set_config("bar { colour red position bottom }\n");
        c.type("\x1b");
        c.drain(300);
        c.type(kPrefix);
        c.type("d");
        EXPECT(c.until([&] { return c.exited(); }), "detach should end it");
        {  // wrong already when a terminal starts: said there, too
            Term late({zero_bin(), "open", "cfg"});
            EXPECT(late.until([&] { return late.bar().find("no such setting") != std::string::npos; }, 6000),
                   "a terminal that starts on a wrong zero.vibe doesn't say so: '%s'", late.bar().c_str());
            late.type(kPrefix);
            late.type("d");
            EXPECT(late.until([&] { return late.exited(); }), "detach should end it");
        }
        close_window("cfg");
        set_config("");
    }

    if (want("inline, Wheel = terminal: the mouse is lent; typing, or a moment, takes it back")) {
        section("inline, Wheel = terminal: the mouse is lent; typing, or a moment, takes it back");
        set_config("mouse { owner zero wheel terminal }\n");
        Term w({zero_bin(), "open", "wt"});
        EXPECT(w.wait_text("$"), "no prompt");
        w.drain();
        w.type("\x1b[<64;10;1M");  // wheel over the program
        EXPECT(w.until([&] { return !w.mouse_on(); }), "the wheel should hand the mouse to the terminal");
        EXPECT(w.bar().find("scrollback") == std::string::npos, "the lend should be invisible on the bar: '%s'", w.bar().c_str());
        w.type(" ");
        w.type("\x7f");
        EXPECT(w.until([&] { return w.mouse_on(); }), "typing should take the mouse back");
        w.drain();
        w.type("\x1b[<64;10;1M");
        EXPECT(w.until([&] { return !w.mouse_on(); }), "the wheel should lend the mouse again");
        const auto lent_at = steady_clock::now();
        EXPECT(w.until([&] { return w.mouse_on(); }, 4000), "the mouse never came back by itself");
        const auto took = duration_cast<milliseconds>(steady_clock::now() - lent_at).count();
        EXPECT(took < 600, "the mouse took %lld ms to come back after the wheel stopped (clicks are lost meanwhile)", static_cast<long long>(took));
        EXPECT(w.bar().find("scrollback") == std::string::npos, "the bar still says scrollback: '%s'", w.bar().c_str());
        // a long scroll: each time zero takes the mouse back, the next tick
        // comes at once (you're still scrolling) -- lent again at once; once
        // the ticks stop, the mouse is back in under a second, however long it went
        for (int k = 0; k < 6; ++k) {
            w.type("\x1b[<64;10;1M");
            EXPECT(w.until([&] { return !w.mouse_on(); }, 400), "a tick mid-scroll wasn't lent at once (%d)", k);
            EXPECT(w.until([&] { return w.mouse_on(); }, 2000), "a lend mid-scroll never ended (%d)", k);
        }
        {
            w.type("\x1b[<64;10;1M");
            EXPECT(w.until([&] { return !w.mouse_on(); }, 400), "the last tick wasn't lent");
            const auto t0 = steady_clock::now();
            EXPECT(w.until([&] { return w.mouse_on(); }, 3000), "the mouse never came back after a long scroll");
            const auto back = duration_cast<milliseconds>(steady_clock::now() - t0).count();
            EXPECT(back < 1000, "after a long scroll the mouse took %lld ms to come back", static_cast<long long>(back));
        }
        w.type(kPrefix);
        w.type("d");
        EXPECT(w.until([&] { return w.exited(); }), "detach should end it");
        close_window("wt");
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
        EXPECT(w.until([&] { return w.screen_has("↑ 18 of "); }), "six quick wheel turns should be 18 rows up (some were lost)");
        {  // output while you read: the view stays on the same lines, as native scrollback does
            const std::string reading = w.row(3);
            EXPECT(w.until([&] { return w.screen_has("new output"); }, 4000), "no note of the new output");
            EXPECT(w.until([&] { return w.screen_has("↑ 58 of "); }, 3000), "the view didn't follow its text up as output came");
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
        const int cm = w.column_of(w.bar_row(), "⌃A");
        w.click(cm + 1, w.bar_row() + 1);
        EXPECT(w.until([&] { return w.screen_has("windows") && !w.screen_has("lines up"); }), "clicking the bar from the history didn't open the menu");
        w.type("\x1b");
        EXPECT(w.until([&] { return !w.screen_has("windows"); }), "menu didn't close");
        w.type(kPrefix);
        w.type("d");
        EXPECT(w.until([&] { return w.exited(); }), "detach should end it");
        close_window("wz");
        set_config("");
    }

    if (want("history: output while you read leaves the view and a selection where they were, however much comes")) {
        section("history: output while you read leaves the view and a selection where they were, however much comes");
        set_config("mouse { owner zero wheel zero }\n");
        Term w({zero_bin(), "open", "flood"});
        EXPECT(w.wait_text("$"), "no prompt");
        // 80 lines; then, once you've had time to scroll up and select, 3000 more; then 9 MB (more than the client holds back
        // for a view it's covered by -- what's read is out of the server's history by then, but the view stays)
        const std::string go = "/tmp/zero-e2e-flood-" + std::to_string(::getpid());
        std::filesystem::remove(go + "1");
        std::filesystem::remove(go + "2");
        w.type("for i in $(seq 1 80); do echo fl$i; done; until [ -e " + go + "1 ]; do sleep 0.1; done; seq 1 3000 | sed 's/^/mid /'; "
               "until [ -e " + go + "2 ]; do sleep 0.1; done; "
               "yes 'flood 0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567' | head -n 90000; echo FLOOD-END\r");
        EXPECT(w.until([&] { return w.screen_has("fl80"); }), "no output");
        w.drain();
        for (int k = 0; k < 4; ++k) w.type("\x1b[<64;10;5M");  // wheel up
        EXPECT(w.until([&] { return w.screen_has("↑ 12 of "); }), "the wheel didn't open zero's history, four turns up");
        w.drain(300);
        int hr = -1;
        for (int k = 1; k < w.rows() - 1 && hr < 0; ++k)
            if (w.row(k).starts_with("fl")) hr = k;
        EXPECT(hr > 0, "no history row");
        const std::string reading = hr > 0 ? w.row(hr) : std::string{};
        // select a word there (a double click), and see its cells change
        const auto plain = w.cells(hr)[2].pen;
        w.click(2, hr + 1);
        w.click(2, hr + 1);
        EXPECT(w.until([&] { return !(w.cells(hr)[2].pen == plain); }), "the double click didn't highlight the word");
        const auto lit = w.cells(hr)[2].pen;
        // the 3000 lines come: the same lines stay under the pointer, and the selection on them
        std::ofstream{go + "1"} << "go";
        EXPECT(w.until([&] { return w.screen_has("new output"); }, 8000), "no note of the new output");
        w.drain(800);
        EXPECT(w.row(hr) == reading, "the lines being read moved: '%s' became '%s'", reading.c_str(), w.row(hr).c_str());
        EXPECT(w.cells(hr)[2].pen == lit, "the selection didn't stay on its word as output came");
        // the 9 MB: still reading
        std::ofstream{go + "2"} << "go";
        for (int k = 0; k < 30; ++k) {
            w.drain(200);
            EXPECT(w.screen_has("lines up"), "the view left the history for a flood (poll %d)", k);
            if (!w.screen_has("lines up")) break;
        }
        // back to the program (esc): its screen is as it is
        w.type("\x1b");
        EXPECT(w.until([&] { return w.screen_has("FLOOD-END"); }, 15000), "the screen after the flood isn't the program's:\n%s", w.screen_text().c_str());
        w.type(kPrefix);
        w.type("d");
        EXPECT(w.until([&] { return w.exited(); }), "detach should end it");
        close_window("flood");
        std::filesystem::remove(go + "1");
        std::filesystem::remove(go + "2");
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
        close_window("leak");
    }

    if (want("split frames: ⌃A | and ⌃A -, each a shell; click to focus, drag a border, ⌃A x closes one")) {
        section("split frames: ⌃A | and ⌃A -, each a shell; click to focus, drag a border, ⌃A x closes one");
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
        // the new frame runs a shell of its own, in the same folder: not a second view of the first
        p.type("echo RIGHT-FRAME-$$\r");
        EXPECT(p.until([&] { return p.count_rows("RIGHT-FRAME") >= 2; }), "the new frame doesn't type");
        EXPECT(p.count_rows("LEFT-FRAME") <= 2, "the new frame shows the first one's output: it should be a shell of its own");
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
        // ⌃A - in the left frame: it splits top and bottom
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
        // the keyboard: ⌃A ⇧→ moves the border right, more ⇧→ keep going
        {
            const int before = p.column_of(5, "│");
            p.click(5, 3);  // the top-left frame has the keys
            p.drain(150);
            p.type(kPrefix);
            p.type("\x1b[1;2C");
            EXPECT(p.until([&] { return p.column_of(5, "│") > before; }), "⌃A ⇧→ didn't move the border (%d)", p.column_of(5, "│"));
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
        // double-click in a frame: the word (as in any terminal), never past the frame; ⌃A z zooms it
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
        EXPECT(p.until([&] { return p.column_of(5, "│") == 0 && p.column_of(15, "│") == 0; }), "⌃A z didn't zoom the frame");
        p.type(kPrefix);
        p.type("z");
        EXPECT(p.until([&] { return p.column_of(5, "│") > 0; }), "⌃A z again didn't unzoom");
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
        // ⌃A x closes the focused frame; back to 2
        p.type(kPrefix);
        p.type("x");
        EXPECT(p.until([&] { return p.bar().find("⊞2") != std::string::npos; }), "⌃A x didn't close a frame: '%s'", p.bar().c_str());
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
        EXPECT(p.until([&] { return !p.screen_has("lines up"); }), "esc didn't return to live");

        // a page is the frame's, not the window's: no line is skipped
        p.type(kPrefix);
        p.type("-");
        EXPECT(p.until([&] { return p.bar().find("⊞3") != std::string::npos; }), "no second split: '%s'", p.bar().c_str());
        p.drain(300);
        p.type("for i in $(seq 1 90); do echo LOW-$i; done\r");
        EXPECT(p.until([&] { return p.screen_has("LOW-90"); }), "the lower frame didn't print");
        p.drain(300);
        const auto up = [&] {
            const std::string t = p.screen_text();
            const auto at = t.find("↑ ");
            return at == std::string::npos ? -1 : std::atoi(t.c_str() + at + std::string_view("↑ ").size());
        };
        p.type("\x1b[<64;25;22M");  // wheel up in the lower frame
        EXPECT(p.until([&] { return up() == 3; }), "the wheel didn't scroll the lower frame: %d\n%s", up(), p.screen_text().c_str());
        p.type("\x1b[5~");
        EXPECT(p.until([&] { return up() > 3; }), "PgUp didn't page");
        p.drain(200);
        EXPECT(up() - 3 >= 5 && up() - 3 <= 14, "PgUp in a frame half the window high went %d lines", up() - 3);

        p.type("\x1b");
        p.drain(150);
        p.type(kPrefix);
        p.type("d");
        EXPECT(p.until([&] { return p.exited(); }), "detach should end it");
        close_window("frame-history");
    }

    if (want("fullscreen: each tab, and each frame, keeps its own place in its history")) {
        section("fullscreen: each tab, and each frame, keeps its own place in its history");
        set_config("general { mode fullscreen }\n");
        Term p({zero_bin(), "open", "places"}, 100, 30);
        EXPECT(p.wait_text("$"), "no prompt");
        const auto fill = [&](const std::string& name) {
            p.type("for i in $(seq 1 200); do echo " + name + "-$i; done\r");
            EXPECT(p.until([&] { return p.screen_has(name + "-200"); }), "%s didn't print", name.c_str());
            p.drain(150);
        };
        const auto wheel = [&](int x, int y, int turns) {
            for (int k = 0; k < std::abs(turns); ++k) p.type("\x1b[<" + std::to_string(turns > 0 ? 64 : 65) + ";" + std::to_string(x) + ";" + std::to_string(y) + "M");
        };
        const auto go = [&](const char* key) {
            p.type(kPrefix);
            p.type(key);
        };
        fill("ONE");
        wheel(10, 5, 12);
        EXPECT(p.until([&] { return p.screen_has("36 of"); }), "tab 1 didn't scroll:\n%s", p.screen_text().c_str());
        p.drain(150);
        const std::string one = p.row(10);
        EXPECT(one.starts_with("ONE-"), "no history on row 10: '%s'", one.c_str());
        go("c");
        EXPECT(p.until([&] { return !p.screen_has("ONE-") && !p.screen_has("lines up"); }), "no new tab");
        p.drain(150);
        fill("TWO");
        wheel(10, 5, 5);
        EXPECT(p.until([&] { return p.screen_has("15 of"); }), "tab 2 didn't scroll");
        p.drain(150);
        const std::string two = p.row(10);
        for (int k = 0; k < 2; ++k) {
            go("p");
            EXPECT(p.until([&] { return p.row(10) == one && p.screen_has("lines up"); }), "back on tab 1, its place was lost ('%s'):\n%s", one.c_str(), p.screen_text().c_str());
            p.drain(150);
            EXPECT(p.row(10) == one, "tab 1 didn't stay on its place");
            go("n");
            EXPECT(p.until([&] { return p.row(10) == two && p.screen_has("lines up"); }), "back on tab 2, its place was lost ('%s'):\n%s", two.c_str(), p.screen_text().c_str());
            p.drain(150);
        }
        // live again by typing: it stays live
        p.type("echo LIVE-$((40+2))\r");
        EXPECT(p.until([&] { return p.screen_has("LIVE-42") && !p.screen_has("lines up"); }), "typing didn't return to live");
        // output while the other tab is shown: still that text
        p.type("(sleep 1; seq -f LATE-%g 50) &\r");
        p.drain(100);
        wheel(10, 5, 5);
        EXPECT(p.until([&] { return p.screen_has("lines up"); }), "no history");
        p.drain(150);
        const std::string read = p.row(10);
        go("p");
        EXPECT(p.until([&] { return p.row(10) == one; }), "tab 1's place was lost");
        p.drain(1500);
        go("n");
        EXPECT(p.until([&] { return p.row(10) == read && p.screen_has("lines up"); }), "output meanwhile moved the place ('%s'):\n%s", read.c_str(), p.screen_text().c_str());
        p.drain(150);
        p.type("\x1b");
        EXPECT(p.until([&] { return p.screen_has("LATE-50") && !p.screen_has("lines up"); }), "esc: not the live screen:\n%s", p.screen_text().c_str());
        go("p");
        EXPECT(p.until([&] { return p.row(10) == one; }), "tab 1's place was lost");
        p.drain(150);
        go("n");
        EXPECT(p.until([&] { return p.screen_has("LATE-50"); }), "no tab 2");
        p.drain(150);
        EXPECT(!p.screen_has("lines up"), "left live, tab 2 came back scrolled");

        // two frames side by side: scrolling one leaves the other where it is
        go("|");
        EXPECT(p.until([&] { return p.bar().find("⊞2") != std::string::npos; }), "no split");
        p.drain(300);
        fill("RIGHT");
        const auto has = [&](const std::string& s) { return p.row(10).find(s) != std::string::npos; };
        const auto word = [&](int from) {  // row 10's word at that column (ASCII up to the border)
            std::string w;
            for (std::size_t c = static_cast<std::size_t>(from); c < p.cells(10).size(); ++c) {
                const auto cp = p.cells(10)[c].cp;
                if (cp <= ' ' || cp > 126) break;
                w += static_cast<char>(cp);
            }
            return w;
        };
        int split_at = 0;
        for (int c = 40; c < 60 && !split_at; ++c)
            if (word(c).starts_with("RIGHT-")) split_at = c;
        EXPECT(split_at > 0, "no right frame:\n%s", p.screen_text().c_str());
        wheel(10, 10, 6);
        EXPECT(p.until([&] { return p.screen_has("lines up") || p.screen_has("18 of"); }), "the left frame didn't scroll");
        p.drain(200);
        const std::string left = word(0), right_live = word(split_at);
        wheel(80, 10, 4);
        EXPECT(p.until([&] { return p.screen_has("12 of") && word(split_at) != right_live; }), "the right frame didn't scroll from its own bottom:\n%s", p.screen_text().c_str());
        p.drain(200);
        EXPECT(word(0) == left, "scrolling the right frame moved the left one from %s to %s", left.c_str(), word(0).c_str());
        const std::string right = word(split_at);
        wheel(10, 10, 1);
        EXPECT(p.until([&] { return p.screen_has("21 of"); }), "the left frame didn't go on from its place:\n%s", p.screen_text().c_str());
        p.drain(200);
        EXPECT(word(split_at) == right, "scrolling the left frame moved the right one from %s to %s", right.c_str(), word(split_at).c_str());
        wheel(80, 10, -4);  // the right one to its bottom: only it is live again
        EXPECT(p.until([&] { return word(split_at) == right_live && !p.screen_has("12 of"); }), "the right frame isn't at its bottom:\n%s", p.screen_text().c_str());
        p.drain(200);
        EXPECT(p.screen_has("21 of"), "the left frame left its place");
        // to another tab and back: both as they were
        wheel(80, 10, 4);
        EXPECT(p.until([&] { return word(split_at) == right; }), "the right frame didn't scroll again");
        p.drain(200);
        const std::string left_now = word(0);
        go("p");
        EXPECT(p.until([&] { return p.row(10) == one; }), "tab 1's place was lost");
        p.drain(150);
        go("n");
        EXPECT(p.until([&] { return word(split_at) == right && word(0) == left_now; }), "the frames lost their places (%s, %s):\n%s", left_now.c_str(), right.c_str(), p.screen_text().c_str());
        p.type("\x1b");
        EXPECT(p.until([&] { return !p.screen_has("1 of") && has("RIGHT-"); }), "esc didn't return to live");
        p.drain(150);
        go("d");
        EXPECT(p.until([&] { return p.exited(); }), "detach should end it");
        close_window("places");
        set_config("");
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
            EXPECT(p.until([&] { return p.on_alt() && p.bar().find("⊞2") != std::string::npos; }), "⌃A %s didn't go fullscreen with 2 frames", key);
            p.drain(300);
        };

        // 1. split, then the new frame's shell exits; the original is still there
        split("|");
        p.drain(300);
        p.type("exit\r");
        one_frame_inline("the new frame exited", "BEFORE-SPLIT");

        // 2. split, then the FIRST frame's shell exits (the other frame becomes the tab)
        split("-");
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

        // 4. ⌃A x closes the focused frame: the other one is left, inline -- and
        //    what it printed while split is in your scrollback, each line once
        p.click(5, 10);  // the left frame (the tab's): it prints, then the right one goes
        p.drain(200);
        p.type("for i in $(seq 1 60); do echo WHILE-SPLIT-$i; done\r");
        EXPECT(p.until([&] { return p.screen_has("WHILE-SPLIT-60"); }), "no output in the frame");
        p.drain(300);
        p.click(70, 10);  // the right frame: ⌃A x closes it
        p.drain(200);
        p.type(kPrefix);
        p.type("x");
        one_frame_inline("⌃A x left one frame", "WHILE-SPLIT-60");
        each_line_once("WHILE-SPLIT-", "joined back inline");
        p.type("echo STILL-TYPING\r");
        EXPECT(p.until([&] { return p.count_rows("STILL-TYPING") >= 2; }), "inline again, the tab doesn't type");

        // 5. Mode set to fullscreen: joining keeps it fullscreen (the setting wins)
        set_config("general { mode fullscreen }\n");
        EXPECT(p.until([&] { return p.on_alt(); }, 4000), "Mode fullscreen didn't take the window");
        split("|");
        p.type(kPrefix);
        p.type("x");
        EXPECT(p.until([&] { return p.bar().find("⊞") == std::string::npos; }), "⌃A x didn't join");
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
        close_window("modes");
    }

    if (want("fullscreen map: the panel with a live preview; enter opens, esc gives the screen back")) {
        section("fullscreen map: the panel with a live preview; enter opens, esc gives the screen back");
        set_config("general { mode fullscreen }\n");
        Term p({zero_bin(), "open", "fullscreen-map"}, 80, 24);
        EXPECT(p.wait_text("$"), "no prompt");
        p.type("echo FULLSCREEN-MAP-LIVE\r");
        EXPECT(p.until([&] { return p.screen_has("FULLSCREEN-MAP-LIVE"); }), "the shell didn't print its marker");
        p.type(kPrefix);
        p.type("s");
        EXPECT(p.until([&] { return p.on_alt() && p.screen_has("New window") && p.screen_has("FULLSCREEN-MAP-LIVE"); }),
               "fullscreen map didn't show the live tab in its preview");
        const int menu_title_row = p.find_row(" windows ");
        const int menu_right_edge = menu_title_row >= 0 ? p.column_of(menu_title_row, "╮") : 0;
        EXPECT(menu_right_edge == 80, "fullscreen map panel stopped at column %d of 80", menu_right_edge);
        EXPECT(p.screen_has("✎") && p.screen_has("✕"), "fullscreen map hid the selected tab's row buttons");
        EXPECT(!p.screen_has("new now") && !p.screen_has("newno"), "the map repeats a meaningless age for a seconds-old tab");
        if (std::getenv("ZERO_E2E_DEBUG")) p.dump();
        EXPECT(!p.screen_has("zoom") && !p.screen_has("⌃Z"), "fullscreen map offered a zoom");
        p.type("\x1b");
        EXPECT(p.until([&] { return !p.screen_has("New window") && p.screen_has("FULLSCREEN-MAP-LIVE"); }),
               "esc didn't close the fullscreen map and give the screen back");
        p.type(kPrefix);
        p.type("s");
        EXPECT(p.until([&] { return p.screen_has("New window"); }), "the map didn't open again");
        p.type("\r");
        EXPECT(p.until([&] { return !p.screen_has("New window") && p.screen_has("FULLSCREEN-MAP-LIVE"); }),
               "enter didn't open the tab");
        p.type(kPrefix);
        p.type("d");
        EXPECT(p.until([&] { return p.exited(); }), "detach should end it");
        close_window("fullscreen-map");
        set_config("");
    }

    if (want("⌃A , renames and goes back where you were; the prefix from the menu is a command, never typed")) {
        section("⌃A , renames and goes back where you were; the prefix from the menu is a command, never typed");
        Term p({zero_bin(), "open", "menukeys"}, 100, 26);
        EXPECT(p.wait_text("$"), "no prompt");
        // ⌃A , then esc: no menu left behind
        p.type(kPrefix);
        p.type(",");
        EXPECT(p.until([&] { return p.screen_has("· automatic"); }), "⌃A , didn't ask for a name");
        p.type("\x1b");
        EXPECT(p.until([&] { return !p.screen_has("New window"); }), "esc from ⌃A , left the menu open");
        // ⌃A , a name ↵: renamed, and the menu's gone
        p.type(kPrefix);
        p.type(",");
        EXPECT(p.until([&] { return p.screen_has("· automatic"); }), "⌃A , didn't ask for a name (again)");
        p.type("notes\r");
        EXPECT(p.until([&] { return p.bar().find("notes") != std::string::npos && !p.screen_has("New window"); }),
               "⌃A , ↵ didn't rename and close: '%s'", p.bar().c_str());
        // the menu open, ⌃A o: settings -- the o is a command, not typed at the shell
        p.type(kPrefix);
        p.type("s");
        EXPECT(p.until([&] { return p.screen_has("New window"); }), "no menu");
        p.type(kPrefix);
        p.type("o");
        EXPECT(p.until([&] { return p.screen_has("settings") && p.screen_has("General"); }), "⌃A o from the menu didn't open settings");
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
        close_window("menukeys");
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
        close_window("settings-down");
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
        close_window("settings-width");
        set_config("");
    }

    if (want("frames: each runs its own shell; ⌃A x ends it (asks if busy); the last frame's ⌃A x closes the tab")) {
        section("frames: each runs its own shell; ⌃A x ends it (asks if busy); the last frame's ⌃A x closes the tab");
        Term p({zero_bin(), "open", "ownframes"}, 100, 30);
        EXPECT(p.wait_text("$"), "no prompt");
        p.type("cd /tmp\r");
        EXPECT(p.until([&] { return p.bar().find("tmp") != std::string::npos; }, 4000), "zero didn't notice the folder: '%s'", p.bar().c_str());
        p.type(kPrefix);
        p.type("|");
        EXPECT(p.until([&] { return p.on_alt() && p.bar().find("⊞2") != std::string::npos; }), "no split");
        p.drain(300);
        p.type("sleep 300\r");  // the new frame: its own shell, in the same folder (its title says tmp), busy
        EXPECT(p.until([&] { return p.row(0).find("─ 2 ") != std::string::npos && p.row(0).find("tmp", p.row(0).find("─ 2 ")) != std::string::npos; }),
               "the new frame's shell didn't start in the same folder: '%s'", p.row(0).c_str());
        p.drain(1500);  // (zero looks at what runs in each shell every 600 ms)
        p.type(kPrefix);
        p.type("x");
        // the question: each choice with its key on it -- ↵ closes, esc keeps
        EXPECT(p.until([&] { return p.bar().find("↵  Close") != std::string::npos && p.bar().find("esc  Keep") != std::string::npos; }),
               "⌃A x on a busy frame didn't ask: '%s'", p.bar().c_str());
        EXPECT(p.bar().find("sleep is running") != std::string::npos, "the question doesn't say what would end: '%s'", p.bar().c_str());
        p.type("y");
        EXPECT(p.until([&] { return !p.on_alt() && p.bar().find("⊞") == std::string::npos; }), "y didn't close the frame (back inline)");
        std::string out;
        run_zero({"ls"}, &out);
        EXPECT(out.find("ownframes") != std::string::npos && out.find("sleep") == std::string::npos,
               "the closed frame's shell still runs:\n%s", out.c_str());
        // the last frame: ⌃A x closes the tab, and with it the window
        p.type(kPrefix);
        p.type("x");
        EXPECT(p.until([&] { return p.exited(); }), "⌃A x on the last frame of the last tab didn't close it");
        run_zero({"ls"}, &out);
        EXPECT(out.find("ownframes") == std::string::npos, "the window outlived its last tab:\n%s", out.c_str());
    }

    if (want("frames say what they show: a title over each, ⌃A w labels them 1–9 then a–z, the menu lists every frame")) {
        section("frames say what they show: a title over each, ⌃A w labels them 1–9 then a–z, the menu lists every frame");
        Term p({zero_bin(), "open", "titled"}, 110, 30);
        EXPECT(p.wait_text("$"), "no prompt");
        p.type(kPrefix);
        p.type("|");
        EXPECT(p.until([&] { return p.on_alt() && p.bar().find("⊞2") != std::string::npos; }), "no split");
        p.drain(300);
        // the top row: each frame's key label, the focused one (2) with the keys
        EXPECT(p.until([&] { return p.row(0).find("─ 1 ") != std::string::npos && p.row(0).find("─ 2 ") != std::string::npos; }),
               "no frame titles on the top row: '%s'", p.row(0).c_str());
        // ⌃A w, then esc -- or a key that isn't a label: never mind. The numbers
        // go, and the key after that is typed as usual (it isn't eaten)
        for (const char* never_mind : {"\x1b", "q"}) {
            p.type(kPrefix);
            p.type("w");
            EXPECT(p.until([&] { return p.screen_has("█"); }), "⌃A w drew no numbers");
            p.type(never_mind);
            EXPECT(p.until([&] { return !p.screen_has("█"); }), "⌃A w then '%s': the numbers stayed", never_mind[0] == 0x1b ? "esc" : never_mind);
            p.drain(200);
        }
        p.type("echo STILL-TYPING-$((2*3))\r");
        EXPECT(p.until([&] { return p.screen_has("STILL-TYPING-6"); }), "after ⌃A w and never mind, typing didn't reach the shell");
        // ⌃A w: big labels; 1 moves the keys to the left frame
        p.type(kPrefix);
        p.type("w");
        EXPECT(p.until([&] { return p.bar().find("go to frame") != std::string::npos; }), "⌃A w didn't ask for a frame: '%s'", p.bar().c_str());
        EXPECT(p.until([&] { return p.screen_has("█"); }), "⌃A w drew no numbers");
        p.type("1");
        EXPECT(p.until([&] { return !p.screen_has("█"); }), "the numbers didn't go");
        p.drain(200);
        p.type("echo LEFT-$((6*7))\r");
        EXPECT(p.until([&] { const int r = p.find_row("LEFT-42"); return r >= 0 && p.column_of(r, "LEFT-42") < 50; }), "⌃A w 1 didn't move the keys left");
        // the menu: the split tab's frames under it
        p.type(kPrefix);
        p.type("s");
        const bool frames_listed = p.until([&] { return p.screen_has("frame 1") && p.screen_has("frame 2"); });
        if (!frames_listed) p.dump();
        EXPECT(frames_listed, "the menu doesn't list the split tab's frames");
        p.type("\x1b");
        p.drain(300);
        p.type(kPrefix);
        p.type("d");
        EXPECT(p.until([&] { return p.exited(); }), "detach should end it");
        close_window("titled");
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
        EXPECT(o.until([&] { return o.screen_has("^Ax"); }), "the prefix should have gone to the inner zero");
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
        EXPECT(o.until([&] { return o.screen_has("^Ay"); }), "the held prefix should have reached the inner zero, then y");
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

        // the hello cut in two by a read is heard all the same...
        o.type("printf '\\033]7777;ze'; sleep 0.3; printf 'ro;on\\033\\\\'; cat -v\r");
        EXPECT(o.until([&] { return o.bar().find("⇄") != std::string::npos; }), "a hello split over two reads should count: '%s'", o.bar().c_str());
        // ...and an inner zero that never said goodbye (the connection dropped) is
        // gone once the tab's own shell has the terminal back: the prefix is yours
        o.type("\x04");  // end cat: the shell is in front again, nothing said
        EXPECT(o.until([&] { return o.bar().find("⇄") == std::string::npos; }, 8000),
               "the tab's shell is back: the bar shouldn't go on saying a zero runs in it: '%s'", o.bar().c_str());

        o.type(kPrefix);
        o.type("x");
        o.until([&] { return o.exited(); });
    }

    if (want("what a program prints is never typed at your shell; a long command opens while tabs print; names and folders are this machine's")) {
        section("what a program prints is never typed at your shell; a long command opens while tabs print; names and folders are this machine's");
        // What `cat` of the wrong file (or the far end of an ssh) does: names
        // the title "touch PWNED" + Enter -- in hex, the one way a control gets
        // into a title -- and asks the terminal to say its title back.
        std::string hex;
        for (const unsigned char ch : std::string_view("touch PWNED\r")) {
            hex += "0123456789abcdef"[ch >> 4];
            hex += "0123456789abcdef"[ch & 15];
        }
        if (FILE* f = std::fopen((sock_dir + "/asktitle").c_str(), "w")) {
            std::fputs("stty -icanon -echo min 0 time 10\n"
                       "printf '\\033[>0t\\033]2;%s\\007\\033[21t' \"$1\"\n"
                       "dd bs=128 count=1 2>/dev/null | od -An -c | tr -d ' \\n'\n"
                       "printf '\\033[>0T'; stty sane\n"
                       "echo; echo TITLE-ASKED\n",
                       f);
            std::fclose(f);
        }
        ::mkdir((sock_dir + "/elsewhere").c_str(), 0755);
        std::remove((sock_dir + "/PWNED").c_str());
        Term t({zero_bin(), "open", "words"});
        EXPECT(t.wait_text("$"), "no prompt");
        t.type("sh ./asktitle " + hex + "\r");
        EXPECT(t.wait_text("TITLE-ASKED"), "the script didn't finish");
        EXPECT(t.screen_has("033]l033\\"), "a title asked for is answered, with no title in it:\n%s", t.screen_text().c_str());
        EXPECT(!t.screen_has("PWNED"), "the program's own words came back as typing:\n%s", t.screen_text().c_str());
        t.type("echo STILL-$((40 + 2))\r");
        EXPECT(t.wait_text("STILL-42"), "the shell should be as it was");
        EXPECT(!std::filesystem::exists(sock_dir + "/PWNED"), "what the program printed ran as a command");

        // COLORTERM doesn't cross ssh: this terminal has none in its environment, and
        // shows it draws 24-bit colour when asked -- the tab's programs are told so
        t.type("echo CT=${COLORTERM}.\r");
        EXPECT(t.wait_text("CT=truecolor."), "a terminal that draws 24-bit colour: its tabs should say COLORTERM=truecolor:\n%s", t.screen_text().c_str());

        // a command far longer than a greeting, while other tabs print as fast
        // as they can (the server reads it and the greeting in one go)
        for (const char* f : {"flood1", "flood2", "flood3"})
            run_zero({"new", "-d", f, "--", "sh", "-c", "exec yes aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"});
        std::string out;
        for (int i = 0; i < 5; ++i) {
            const std::string name = "long" + std::to_string(i);
            run_zero({"new", "-d", name, "--", "sh", "-c", "sleep 30 # " + std::string(6000, 'x')}, &out);
            EXPECT(out.find("opened window " + name) != std::string::npos, "a 6 KB command didn't open its window:\n%s", out.c_str());
            run_zero({"close", name});
        }
        for (const char* f : {"flood1", "flood2", "flood3"}) run_zero({"close", f});

        // two windows never share a name: a name is compared as it's kept (controls are spaces)
        run_zero({"new", "-d", "x y", "--", "sleep", "30"});
        run_zero({"new", "-d", "p", "--", "sleep", "30"});
        run_zero({"rename", "p", std::string("x\x01") + "y"}, &out);
        EXPECT(out.find("taken") != std::string::npos, "renaming to a name another window has (once kept) should be refused:\n%s", out.c_str());

        // a folder on another machine (an ssh session there said where IT is)
        // isn't where a new tab starts here
        t.type("printf '\\033]7;file://another-machine.invalid" + sock_dir + "/elsewhere\\033\\\\'; echo SAID\"\"-IT\r");
        EXPECT(t.wait_text("SAID-IT"), "no output");
        t.drain(300);
        t.type(kPrefix);
        t.type("c");
        t.drain(500);
        t.type("case $PWD in */elsewhere) echo REM\"\"OTE;; *) echo LOC\"\"AL;; esac\r");
        EXPECT(t.until([&] { return t.screen_has("LOCAL") || t.screen_has("REMOTE"); }), "the new tab didn't answer");
        EXPECT(!t.screen_has("REMOTE"), "a new tab started in another machine's folder:\n%s", t.screen_text().c_str());

        t.type(kPrefix);
        t.type("d");
        t.until([&] { return t.exited(); });
        for (const char* w : {"x y", "p"}) run_zero({"close", w});
        close_window("words");
    }

    if (want("a window in the menu shows all its tabs as live cards; a click opens one (fullscreen too)")) {
        section("a window in the menu shows all its tabs as live cards; a click opens one (fullscreen too)");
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
        EXPECT(d.until([&] { return d.screen_has("New window"); }), "menu didn't open");
        // up to the window's own row (the tab you're on is selected; its window is above its tabs)
        for (int k = 0; k < 3; ++k) d.type("\x1b[A");
        EXPECT(d.until([&] { return d.screen_has("3 tabs"); }),
               "selecting the window didn't show its tabs");
        EXPECT(d.until([&] { return d.screen_has("CARD-ONE") && d.screen_has("CARD-TWO") && d.screen_has("CARD-THREE"); }, 3000),
               "not every tab's screen is on its card");
        if (std::getenv("ZERO_E2E_DEBUG")) d.dump();
        // click the first tab's card: it opens
        const int r = d.find_row("CARD-ONE");
        d.click(d.column_of(r, "CARD-ONE") + 1, r + 1);
        EXPECT(d.until([&] { return !d.screen_has("windows"); }), "clicking a card didn't open it");
        EXPECT(d.until([&] { return d.screen_has("CARD-ONE") && !d.screen_has("CARD-THREE"); }), "the card's tab isn't the one shown: %s", d.screen_text().c_str());
        // the menu again, then esc: the screen comes back as it was
        d.type(kPrefix);
        d.type("s");
        EXPECT(d.until([&] { return d.screen_has("New window"); }), "menu didn't open again");
        d.type("\x1b");
        EXPECT(d.until([&] { return !d.screen_has("windows") && d.screen_has("CARD-ONE"); }), "menu didn't close, or the screen didn't come back");
        d.type(kPrefix);
        d.type("d");
        EXPECT(d.until([&] { return d.exited(); }), "detach should end it");
        close_window("cards");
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
        close_window("keys2");
    }

    if (want("pictures in frames: a split tab shows an image its program placed, where it is, and drops it when the program does")) {
        section("pictures in frames: a split tab shows an image its program placed, where it is, and drops it when the program does");
        // (a terminal that says its cell in pixels, and answers the graphics query: this one's toe)
        Term p({zero_bin(), "open", "pics"}, 100, 30, 10, 20);
        EXPECT(p.wait_text("$"), "no prompt");
        p.type(kPrefix);
        p.type("|");
        EXPECT(p.until([&] { return p.on_alt() && p.row(5).find("│") != std::string::npos; }), "no split: %s", p.row(5).c_str());
        p.drain(300);
        EXPECT(p.images() == 0, "a picture before any was placed");
        // the shell's terminal has a size in pixels (what icat, chafa and timg read to scale a picture)
        p.type("python3 -c 'import fcntl,termios,struct;r,c,x,y=struct.unpack(\"HHHH\",fcntl.ioctl(0,termios.TIOCGWINSZ,bytes(8)));print(\"PX\",x//c,y//r)'\r");
        EXPECT(p.until([&] { return p.screen_has("PX 10 20"); }, 6000), "the shell's terminal has no pixel size:\n%s", p.screen_text().c_str());
        // and a program that asks whether this terminal draws graphics is answered (by the server's emulator: the terminal never sees the question here)
        p.type("stty -icanon -echo min 0 time 10; printf '\\033_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA\\033\\\\'; cat -v; stty sane; echo ASKED$((6*7))\r");
        EXPECT(p.until([&] { return p.screen_has("ASKED42"); }, 8000), "the query never ended");
        EXPECT(p.count_rows("Gi=31;OK") == 1, "the graphics query should be answered once (%d)", p.count_rows("Gi=31;OK"));
        // 2x1 pixels, over 3x2 cells, at the right frame's cursor
        p.type("printf '\\033_Ga=T,f=24,s=2,v=1,i=9,c=3,r=2,q=2;/wAA/wAA\\033\\\\'; echo PLACED\r");
        EXPECT(p.until([&] { return p.count_rows("PLACED") >= 2 && p.images() > 0; }, 6000),
               "the picture didn't reach the terminal (%zu placements)\n%s", p.images(), p.screen_text().c_str());
        if (p.images() > 0) {
            const auto& pl = p.placements().front();
            EXPECT(pl.col >= 50 && pl.col < 100 && pl.row >= 0 && pl.row < 30, "the picture is at column %d row %d: not in the right frame", pl.col, pl.row);
        }
        p.type("printf '\\033_Ga=d,d=a\\033\\\\'; echo GONE\r");
        EXPECT(p.until([&] { return p.count_rows("GONE") >= 2 && p.images() == 0; }, 6000), "the picture stayed after the program deleted it (%zu)", p.images());
        p.type("printf '\\033_Ga=T,f=24,s=2,v=1,i=9,c=3,r=2,q=2;/wAA/wAA\\033\\\\'; echo AGAIN\r");
        EXPECT(p.until([&] { return p.count_rows("AGAIN") >= 2 && p.images() > 0; }, 6000), "a picture placed again didn't show");
        // a panel over the frames: the picture comes off (it'd be drawn over the panel's text), and is back when the panel closes
        p.type(kPrefix);
        p.type("s");
        EXPECT(p.until([&] { return p.images() == 0; }, 4000), "a picture stayed over the panel");
        p.type("\x1b");
        EXPECT(p.until([&] { return p.images() > 0; }, 6000), "the picture didn't come back when the panel closed");
        // the terminal refuses it (an error answer naming it): it is sent again, under another id
        if (p.images() > 0) {
            const std::uint32_t was = p.placements().front().image_id;
            EXPECT(was >= 0x5a000000u, "the picture's id (%u) isn't one of zero's", was);
            p.type("\x1b_Gi=" + std::to_string(was) + ";ENOENT:gone\x1b\\");
            EXPECT(p.until([&] {
                       for (const auto& pl : p.placements())
                           if (pl.image_id != was && pl.image_id >= 0x5a000000u) return true;
                       return false;
                   }, 6000),
                   "a picture the terminal refused wasn't sent again");
            EXPECT(p.count_rows("ENOENT") == 0, "the terminal's answer was typed into the shell:\n%s", p.screen_text().c_str());
        }
    }

    if (want("clusters: a window named with a family emoji and a flag shows whole in the panel, on a terminal that draws clusters")) {
        section("clusters: a window named with a family emoji and a flag shows whole in the panel, on a terminal that draws clusters");
        // (this terminal is toe's: it answers DECRQM 2027 as set, so zero draws a cluster as one glyph)
        const std::string name = "a\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7\xf0\x9f\x87\xa9\xf0\x9f\x87\xaa"
                                 "b";
        Term c({zero_bin(), "open", "famly"}, 100, 30);
        EXPECT(c.wait_text("$"), "no prompt");
        run_zero({"rename", "famly", name});
        c.type(kPrefix);
        c.type("s");
        EXPECT(c.until([&] { return c.screen_has("a\xf0\x9f\x91\xa8\xf0\x9f\x87\xa9" "b"); }, 6000),
               "the clusters aren't one cell each in the panel:\n%s", c.screen_text().c_str());
        EXPECT(c.has_cluster(0x1F468, U"\u200d\U0001F469\u200d\U0001F467"), "the family wasn't drawn whole");
        EXPECT(c.has_cluster(0x1F1E9, U"\U0001F1EA"), "the flag wasn't drawn whole");
        c.type("\x1b");
        c.type(kPrefix);
        c.type("d");
        EXPECT(c.until([&] { return c.exited(); }), "detach should end it");
        close_window(name);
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
        close_window("native");
    }

    // ── inline, the hard cases: what real programs do on the main screen ──
    // Every line of the terminal, scrollback and screen, top to bottom.
    const auto every_line = [](const Term& t) {
        std::vector<std::string> out;
        for (std::int64_t a = 0; a < t.model_top() + t.rows(); ++a) out.push_back(t.line(a));
        return out;
    };
    // The bar is zero's: one on screen, never in the scrollback.
    const auto one_bar = [&](const Term& t, const char* when) {
        int bars = 0;
        for (int r = 0; r < t.rows(); ++r) bars += t.row(r).find("⌃A") != std::string::npos && t.row(r).find("⚡") != std::string::npos;
        EXPECT(bars == 1, "%s: %d bars on screen:\n%s", when, bars, t.screen_text().c_str());
        for (std::int64_t a = 0; a < t.model_top(); ++a)
            if (const auto l = t.line(a); l.find("⚡") != std::string::npos && l.find("⌃A") != std::string::npos) {
                EXPECT(false, "%s: the bar went into the scrollback: '%s'", when, l.c_str());
                break;
            }
    };

    if (want("inline, a program's own scroll region (apt's progress line): the bar stays, every line reaches the scrollback once")) {
        section("inline, a program's own scroll region (apt's progress line): the bar stays, every line reaches the scrollback once");
        Term t({zero_bin(), "open", "region"}, 80, 24);
        EXPECT(t.wait_text("$"), "no prompt");
        t.drain(200);
        // as apt does: a region above its last row, a status line there, lines scrolling inside
        t.type("printf '\\033[1;22r\\033[23;1H[progress]\\033[22;1H'; for i in $(seq 10 69); do echo APT$i; done; printf '\\033[r\\033[23;1H\\033[K'; echo REGION-DONE\r");
        EXPECT(t.until([&] { return t.find_row("REGION-DONE") >= 0 && t.row(t.find_row("REGION-DONE")).starts_with("REGION"); }, 6000), "the program didn't finish");
        t.drain(300);
        one_bar(t, "after a scroll region");
        const auto all = every_line(t);
        int seen = 0;
        for (int i = 10; i < 70; ++i) {
            const int n = static_cast<int>(std::ranges::count(all, "APT" + std::to_string(i)));
            seen += n == 1;
            if (n != 1) EXPECT(false, "APT%d is in the terminal %d times", i, n);
            if (n != 1) break;
        }
        EXPECT(seen == 60, "%d of 60 lines once each", seen);
        EXPECT(!t.screen_has("[progress]"), "the program's status line outlived it");
        t.type(kPrefix);
        t.type("d");
        EXPECT(t.until([&] { return t.exited(); }), "detach should end it");
        close_window("region");
    }

    if (want("inline, a program asks where its cursor is (zsh, fish, readline): the answer is its own screen's")) {
        section("inline, a program asks where its cursor is (zsh, fish, readline): the answer is its own screen's");
        Term t({zero_bin(), "open", "cpr"}, 80, 24);
        EXPECT(t.wait_text("$"), "no prompt");
        t.drain(200);
        t.type("clear; bash -c 'printf abc\\\\033[6n; IFS=\\; read -rs -d R row col; echo; echo CPR-AT=${row#*[},$col'\r");
        int r = -1;
        EXPECT(t.until([&] {
                   for (int k = 0; k < t.rows(); ++k)
                       if (t.row(k).starts_with("CPR-AT=")) return (r = k) >= 0;
                   return false;
               }, 4000), "the program got no answer:\n%s", t.screen_text().c_str());
        const std::string at = r >= 0 ? t.row(r).substr(7) : "";
        const int asked_on = t.find_row("abc");  // (the row it asked from: where "abc" is)
        EXPECT(at == std::to_string(asked_on + 1) + ",4", "the cursor reply was '%s', not '%d,4'", at.c_str(), asked_on + 1);
        EXPECT(!t.screen_has("[") || t.find_row("AT=") >= 0, "a reply leaked onto the screen");
        one_bar(t, "after a cursor query");
        t.type(kPrefix);
        t.type("d");
        EXPECT(t.until([&] { return t.exited(); }), "detach should end it");
        close_window("cpr");
    }

    if (want("inline, the last column, wide characters and a resize mid-stream: lines wrap as the terminal's, nothing doubles, one bar")) {
        section("inline, the last column, wide characters and a resize mid-stream: lines wrap as the terminal's, nothing doubles, one bar");
        Term t({zero_bin(), "open", "edges"}, 80, 24);
        EXPECT(t.wait_text("$"), "no prompt");
        t.drain(200);
        // exactly as wide as the terminal, then a character (the pending wrap), then wide ones at the edge
        t.type("printf '%080d' 0; printf 'X\\n'; printf '%079d世界\\n' 0; echo EDGE-DONE\r");
        EXPECT(t.until([&] { return t.count_rows("EDGE-DONE") >= 2; }), "no output");
        if (std::getenv("ZERO_E2E_DEBUG")) t.dump();
        {
            const int r = t.find_row(std::string(80, '0'));
            EXPECT(r >= 0 && t.row(r + 1) == "X", "a full-width line didn't wrap as the terminal's: '%s' / '%s'", r >= 0 ? t.row(r).c_str() : "?",
                   r >= 0 ? t.row(r + 1).c_str() : "?");
            int w = -1;
            for (int k = 0; k < t.rows(); ++k)
                if (t.row(k) == std::string(79, '0')) w = k;
            EXPECT(w >= 0 && t.row(w + 1).starts_with("世界"), "a wide character at the last column didn't wrap whole: '%s'", w >= 0 ? t.row(w + 1).c_str() : "?");
        }
        one_bar(t, "after the edges");
        // idle: the window resized while nothing prints (the usual case)
        t.type("clear; for i in $(seq 1 100); do echo I$i; done\r");
        EXPECT(t.until([&] { return t.screen_has("I100"); }), "no output");
        t.drain(300);
        for (const auto& [c, r] : {std::pair{60, 20}, {100, 30}, {80, 24}, {80, 14}, {80, 24}}) {
            t.resize(c, r);
            t.drain(400);
            if (std::getenv("ZERO_E2E_DEBUG")) {
                const auto all = every_line(t);
                int dup = 0, miss = 0;
                for (int i = 1; i <= 100; ++i) {
                    const auto n = std::ranges::count(all, "I" + std::to_string(i));
                    dup += n > 1, miss += n == 0;
                }
                std::fprintf(stderr, "    after %dx%d: %d doubled, %d missing, history %d, cursor row %d, bar row %d\n", c, r, dup, miss, t.history_rows(),
                             t.model_cursor_row(), t.bar_row());
            }
        }
        {
            const auto all = every_line(t);
            int dup = 0;
            for (int i = 1; i <= 100; ++i) dup += std::ranges::count(all, "I" + std::to_string(i)) > 1;
            EXPECT(dup == 0, "idle resizes doubled %d lines", dup);
            one_bar(t, "after idle resizes");
        }
        // a stream, and the terminal resized three times while it runs
        t.type("for i in $(seq 1 600); do echo R$i; done; echo STREAM-DONE\r");
        t.drain(30);
        t.resize(60, 20);
        t.drain(40);
        t.resize(100, 30);
        t.drain(40);
        t.resize(80, 24);
        EXPECT(t.until([&] { return t.find_row("STREAM-DONE") >= 0 && t.row(t.find_row("STREAM-DONE")).starts_with("STREAM"); }, 8000), "the stream didn't finish");
        t.drain(400);
        one_bar(t, "after resizes mid-stream");
        const auto all = every_line(t);
        int last = 0, doubled = 0, missing = 0;
        for (const auto& l : all)
            if (l.size() > 1 && l[0] == 'R' && std::isdigit(static_cast<unsigned char>(l[1])) && l.find_first_not_of("0123456789", 1) == std::string::npos) {
                const int i = std::atoi(l.c_str() + 1);
                if (i <= last) ++doubled;
                else missing += i - last - 1;
                last = std::max(last, i);
            }
        EXPECT(doubled == 0 && missing == 0 && last == 600, "the stream through resizes: %d doubled, %d missing, last R%d", doubled, missing, last);
        if (doubled) {
            int prev = 0;
            for (std::size_t k = 0; k < all.size(); ++k) {
                const auto& l = all[k];
                if (l.size() > 1 && l[0] == 'R' && std::isdigit(static_cast<unsigned char>(l[1])) && l.find_first_not_of("0123456789", 1) == std::string::npos) {
                    const int i = std::atoi(l.c_str() + 1);
                    if (i <= prev) std::fprintf(stderr, "    doubled R%d at line %zu (history %d): around: '%s' '%s' '%s'\n", i, k, t.history_rows(),
                                                k ? all[k - 1].c_str() : "", l.c_str(), k + 1 < all.size() ? all[k + 1].c_str() : "");
                    prev = std::max(prev, i);
                }
            }
        }
        t.type(kPrefix);
        t.type("d");
        EXPECT(t.until([&] { return t.exited(); }), "detach should end it");
        close_window("edges");
    }

    if (want("inline, a fresh tab over a long scrollback, resized smaller and bigger: not a line of the scrollback lost or doubled")) {
        section("inline, a fresh tab over a long scrollback, resized smaller and bigger: not a line of the scrollback lost or doubled");
        Term t({"/bin/sh", "-c", "for i in $(seq 1 120); do echo old$i; done; exec " + std::string(zero_bin()) + " open resized"}, 80, 24);
        EXPECT(t.until([&] { return t.screen_has("$"); }, 20000), "no prompt");
        t.drain(300);
        one_bar(t, "started over a long scrollback");
        if (std::getenv("ZERO_E2E_DEBUG"))
            for (std::int64_t a = std::max<std::int64_t>(0, t.model_top() - 4); a < t.model_top() + t.rows(); ++a) std::fprintf(stderr, "    %3lld|%s\n", static_cast<long long>(a), t.line(a).c_str());
        for (const auto& [c, r] : {std::pair{80, 14}, {80, 30}, {60, 18}, {120, 34}, {80, 24}}) {
            t.resize(c, r);
            t.drain(500);
            const auto all = every_line(t);
            int lost = 0, twice = 0;
            for (int i = 1; i <= 120; ++i) {
                const auto n = std::ranges::count(all, "old" + std::to_string(i));
                lost += n == 0, twice += n > 1;
            }
            EXPECT(lost == 0 && twice == 0, "after resizing to %dx%d: %d lines of the scrollback lost, %d doubled", c, r, lost, twice);
            if (std::getenv("ZERO_E2E_DEBUG"))
                for (std::int64_t a = std::max<std::int64_t>(0, t.model_top() - 4); a < t.model_top() + 3; ++a) std::fprintf(stderr, "    %3lld|%s\n", static_cast<long long>(a), t.line(a).c_str());
            one_bar(t, "after a resize over a long scrollback");
        }
        t.type(kPrefix);
        t.type("d");
        EXPECT(t.until([&] { return t.exited(); }), "detach should end it");
        close_window("resized");
    }

    if (want("inline, the wheel in a flood: lent at once, no mouse report ever reaches the shell, a key brings it back")) {
        section("inline, the wheel in a flood: lent at once, no mouse report ever reaches the shell, a key brings it back");
        Term t({zero_bin(), "open", "flood"}, 100, 30);
        EXPECT(t.wait_text("$"), "no prompt");
        t.drain(200);
        t.type("seq 1 200000 | tail -c 999999; echo FLOOD-DONE\r");
        t.drain(20);
        const auto t0 = steady_clock::now();
        t.type("\x1b[<64;10;5M");
        EXPECT(t.until([&] { return !t.mouse_on(); }, 2000), "the wheel in a flood didn't hand the terminal its mouse");
        const auto lent_ms = duration_cast<milliseconds>(steady_clock::now() - t0).count();
        EXPECT(lent_ms < 250, "the wheel took %lld ms to hand the mouse over in a flood", static_cast<long long>(lent_ms));
        // what a terminal sends while zero hands the mouse over: more ticks, a click, a release
        t.type("\x1b[<64;10;5M\x1b[<65;10;5M\x1b[<0;10;5M\x1b[<0;10;5m");
        EXPECT(t.until([&] { return t.find_row("FLOOD-DONE") >= 0 && t.row(t.find_row("FLOOD-DONE")).starts_with("FLOOD"); }, 15000), "the flood didn't finish");
        t.type("echo AFTER-$((20+22))\r");
        EXPECT(t.until([&] { return t.screen_has("AFTER-42") && t.mouse_on(); }), "a key after the flood didn't type, or didn't take the mouse back");
        for (const auto& l : every_line(t))
            if (l.find("<64;") != std::string::npos || l.find("<0;10") != std::string::npos || l.find("[M") != std::string::npos) {
                EXPECT(false, "a mouse report reached the shell: '%s'", l.c_str());
                break;
            }
        one_bar(t, "after the flood");
        t.type(kPrefix);
        t.type("d");
        EXPECT(t.until([&] { return t.exited(); }), "detach should end it");
        close_window("flood");
    }

    if (want("inline, a program's clear: its screen clears, your scrollback stays")) {
        section("inline, a program's clear: its screen clears, your scrollback stays");
        Term t({zero_bin(), "open", "clearing"}, 80, 24);
        EXPECT(t.wait_text("$"), "no prompt");
        t.type("for i in $(seq 1 60); do echo KEEP$i; done\r");
        EXPECT(t.until([&] { return t.screen_has("KEEP60"); }), "no output");
        t.drain(200);
        t.clear_raw();
        t.type("printf '\\033[H\\033[2J\\033[3J'; echo CLEARED\r");  // what `clear` sends on most systems
        EXPECT(t.until([&] { return t.screen_has("CLEARED") && !t.screen_has("KEEP60"); }), "the program's clear didn't clear its screen");
        t.drain(200);
        // (what was on its screen is erased, as \e[2J does; what scrolled off before stays)
        EXPECT(t.history_has("KEEP1") && t.history_has("KEEP30"), "a program's clear wiped the terminal's scrollback (other tabs' history too)");
        EXPECT(t.raw().find("\x1b[3J") == std::string::npos, "zero passed a program's ED 3 to the terminal");
        if (std::getenv("ZERO_E2E_DEBUG")) std::fprintf(stderr, "    history %d, has KEEP1 %d KEEP60 %d\n", t.history_rows(), t.history_has("KEEP1"), t.history_has("KEEP60"));
        one_bar(t, "after a clear");
        t.type(kPrefix);
        t.type("d");
        EXPECT(t.until([&] { return t.exited(); }), "detach should end it");
        close_window("clearing");
    }

    if (want("a phone over ssh (40 columns): the bar, the menu, and settings all fit and work")) {
        section("a phone over ssh (40 columns): the bar, the menu, and settings all fit and work");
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
        close_window("phone");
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
        EXPECT(d.until([&] { return d.screen_has("New window"); }), "menu didn't open");
        EXPECT(d.until([&] { return d.screen_has("✗ make deploy"); }), "the failed command isn't on its row");
        if (std::getenv("ZERO_E2E_DEBUG")) d.dump();
        d.type("\x1b");
        EXPECT(d.until([&] { return !d.screen_has("windows"); }), "menu didn't close");
        d.type(kPrefix);
        d.type("d");
        EXPECT(d.until([&] { return d.exited(); }), "detach should end it");
        close_window("cmds");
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
        close_window("spin");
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
            EXPECT(line.ends_with("─"), "the divider doesn't run the full width: '%s'", line.c_str());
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
        close_window("direct");
    }

    if (want("restart-server, twice in a row: a window nobody showed keeps every line of its history and its running program")) {
        section("restart-server, twice in a row: a window nobody showed keeps every line of its history and its running program");
        // in the background: 400 lines, then a program that prints only later
        run_zero({"new", "-d", "quietbg", "--", "sh", "-c",
                  "seq 1 400 | sed 's/^/bg-line-/'; echo BG-HISTORY-END; read x; echo BG-LATER-$x; exec sh"});
        Term w({zero_bin(), "open", "front"}, 100, 30);
        EXPECT(w.wait_text("$"), "no prompt");
        w.drain(800);  // (the background window has printed and been saved)
        std::string out;
        run_zero({"restart-server"}, &out);
        EXPECT(out.find("zero restarted") != std::string::npos, "restart-server said: %s", out.c_str());
        EXPECT(w.until([&] { return w.bar().find("nothing lost") != std::string::npos; }, 8000), "the shown window didn't come back: '%s'", w.bar().c_str());
        // again, at once: what the first restart hasn't put back yet goes on as it is
        run_zero({"restart-server"}, &out);
        EXPECT(out.find("zero restarted") != std::string::npos, "the second restart-server said: %s", out.c_str());
        w.drain(300);
        w.type("echo FRONT-OK\r");
        EXPECT(w.until([&] { return w.count_rows("FRONT-OK") >= 2; }, 8000), "keys don't reach the shown window's shell after two restarts");
        w.type(kPrefix);
        w.type("d");
        EXPECT(w.until([&] { return w.exited(); }), "detach should end it");
        // the background window: all its history, and the same program, still waiting
        Term b({zero_bin(), "open", "quietbg", "--history", "0"}, 100, 30);
        EXPECT(b.until([&] { return b.screen_has("BG-HISTORY-END"); }, 5000), "the background window lost its screen");
        b.drain(300);
        for (const char* line : {"bg-line-1", "bg-line-200", "bg-line-400"})
            EXPECT(b.screen_has(line) || b.history_has(line), "the background window lost '%s' of its history", line);
        b.type("hello\r");
        EXPECT(b.until([&] { return b.screen_has("BG-LATER-hello"); }), "the background window's program didn't survive the restarts");
        b.type(kPrefix);
        b.type("d");
        EXPECT(b.until([&] { return b.exited(); }), "detach should end it");
        close_window("quietbg");
        close_window("front");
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
        EXPECT(out.find("zero restarted") != std::string::npos, "restart-server said: %s", out.c_str());
        // the terminal reattaches by itself, to the same window and tab
        EXPECT(w.until([&] { return w.bar().find("⚡ live") != std::string::npos && w.screen_has("PID-"); }, 8000),
               "the window didn't come back: '%s'", w.bar().c_str());
        w.drain(500);
        // ...in place: nothing said on the way, not a line of the tab again in the
        // terminal's scrollback, and a word on the bar that it happened
        EXPECT(!w.screen_has("[zero]") && !w.history_has("[zero]") && !w.history_has("zero stopped"),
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
        close_window("live");
    }

    if (want("an upgrade to a zero that's slow to start happens; to one that doesn't start, it doesn't, and nothing is lost")) {
        section("an upgrade to a zero that's slow to start happens; to one that doesn't start, it doesn't, and nothing is lost");
        Term w({zero_bin(), "open", "slowup"}, 100, 30);
        EXPECT(w.wait_text("$"), "no prompt");
        w.type("KEPT=yes\r");
        w.drain(300);
        const std::string exe = sock_dir + "/slow-zero";
        const auto upgrade = [&](const std::string& script) {
            std::ofstream(exe) << script;
            std::filesystem::permissions(exe, std::filesystem::perms::owner_all);
            auto s = zero::sys::connect_at(sock_dir + "/sock");
            const std::string ask = zero::proto::handoff_request(exe);
            EXPECT(s && s->write_all(ask.data(), ask.size()), "couldn't ask the server to hand over");
            char b;
            if (s) (void)s->read_blocking(&b, 1, 2000);  // (it closes its end once it has read it)
        };
        upgrade("#!/bin/sh\nexit 3\n");
        EXPECT(w.until([&] { return w.bar().find("couldn't restart · nothing changed") != std::string::npos; }, 6000), "a zero that doesn't start: nothing was said: '%s'", w.bar().c_str());
        upgrade("#!/bin/sh\n[ \"$1\" = version ] && sleep 3\nexec " + std::string(zero_bin()) + " \"$@\"\n");
        EXPECT(w.until([&] { return w.bar().find("nothing lost") != std::string::npos; }, 12000), "it didn't restart as the slow one: '%s'", w.bar().c_str());
        w.type("echo KEPT-$KEPT\r");
        EXPECT(w.until([&] { return w.screen_has("KEPT-yes"); }), "not the same shell after it");
        w.type(kPrefix);
        w.type("d");
        EXPECT(w.until([&] { return w.exited(); }), "detach should end it");
        close_window("slowup");
        std::filesystem::remove(exe);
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
        close_window("left-a");
        close_window("left-b");
    }

    if (want("two terminals of different sizes: reading back in one while the other is typed in -- neither moves the other")) {
        section("two terminals of different sizes: reading back in one while the other is typed in -- neither moves the other");
        set_config("mouse { owner zero wheel zero }\n");
        Term big({zero_bin(), "open", "reads"}, 110, 30);
        EXPECT(big.wait_text("$"), "no prompt");
        // lines that wrap in the small terminal, and don't in the big one
        big.type("for i in $(seq 100 299); do printf 'rd%d %085d\\n' $i 0; done\r");
        EXPECT(big.until([&] { return big.screen_has("rd299"); }), "no output");
        Term small({zero_bin(), "open", "reads"}, 70, 16);
        EXPECT(small.until([&] { return small.screen_has("rd299"); }), "the second terminal doesn't show the tab");
        small.drain(200);
        for (int k = 0; k < 10; ++k) small.type("\x1b[<64;10;5M");  // wheel up
        EXPECT(small.until([&] { return small.screen_has("↑ 30 of "); }), "the wheel didn't open the history");
        small.drain(200);
        const auto first = [&] {  // the first line that begins in its view, below the header's row (that one grows over it)
            for (int r = 1; r < small.bar_row(); ++r)
                if (const std::string t = small.row(r); t.starts_with("rd")) return std::atoi(t.c_str() + 2);
            return -1;
        };
        const int was = first();
        EXPECT(was > 0, "no line in the view:\n%s", small.screen_text().c_str());
        // the big one is typed in: the tab goes to its size -- and stays there, however much is printed
        big.type("stty size; for i in $(seq 1 40); do echo more$i; sleep 0.02; done; stty size; echo reads-done\r");
        EXPECT(big.until([&] { return big.row(big.bar_row() - 2).starts_with("reads-done"); }, 15000), "the command didn't end:\n%s", big.screen_text().c_str());
        EXPECT(big.screen_has("29 110") && !big.screen_has("15 70"), "the terminal that reads took the size from the one typed in:\n%s", big.screen_text().c_str());
        small.drain(300);
        const int now = first();
        // (its first row may have been the second half of a line that is one row now)
        EXPECT(now == was || now == was - 1, "the text being read moved: from line %d to line %d\n%s", was, now, small.screen_text().c_str());
        // back at the bottom: what the big one printed
        small.type("\x1b");
        EXPECT(small.until([&] { return small.screen_has("reads-done"); }), "esc didn't go back to the live screen:\n%s", small.screen_text().c_str());
        // typed past the small one's edge: it comes along
        big.type("echo " + std::string(80, 'z') + "EDGE");
        EXPECT(small.until([&] { return small.screen_has("zzzEDGE"); }), "what's typed past the small terminal's edge can't be seen there:\n%s", small.screen_text().c_str());
        big.type("\x15");
        big.type(kPrefix);
        big.type("d");
        EXPECT(big.until([&] { return big.exited(); }), "detach should end it");
        small.type(kPrefix);
        small.type("d");
        EXPECT(small.until([&] { return small.exited(); }), "detach should end it");
        close_window("reads");
        set_config("");
    }

    if (want("fullscreen, two terminals scrolling one tab whose program reprints its history at each size: neither jumps")) {
        section("fullscreen, two terminals scrolling one tab whose program reprints its history at each size: neither jumps");
        set_config("general { mode fullscreen }\n");
        // as maya's inline apps do: a new width clears the scrollback and prints it all again, wrapped to it
        const std::string app = sock_dir + "/reprints";
        {
            std::ofstream f(app);
            f << "#!/bin/bash\n"
                 "draw() {\n"
                 "  local c; c=$(stty size </dev/tty); c=${c#* }\n"
                 "  printf '\\033[?2026h\\033[2J\\033[3J\\033[H'\n"
                 "  awk -v c=$c 'BEGIN { for (k = 100; k < 500; k++) { l = \"P\" k \":\"; for (j = 0; j < 6 + k % 19; j++) { w = \"w\" (k * 31 + j);"
                 " if (length(l) + length(w) + 4 > c) { print \"| \" l; l = w } else l = l \" \" w } print \"| \" l; print \"\" } }'\n"
                 "  printf 'APP-READY-%s> \\033[?2026l' $c\n"
                 "}\n"
                 "trap draw WINCH\ndraw\nwhile :; do sleep 0.05; done\n";
        }
        Term one({zero_bin(), "open", "turns"}, 110, 30);
        EXPECT(one.wait_text("$"), "no prompt");
        one.type("exec bash " + app + "\r");
        EXPECT(one.until([&] { return one.screen_has("APP-READY-110"); }), "the program didn't draw:\n%s", one.screen_text().c_str());
        Term two({zero_bin(), "open", "turns"}, 70, 22);
        EXPECT(two.until([&] { return two.screen_has("P499"); }), "the second terminal doesn't show the tab:\n%s", two.screen_text().c_str());
        two.drain(300);
        const auto first = [](const Term& t) {  // the first paragraph that starts in its view
            for (int r = 1; r < t.rows() - 1; ++r)
                if (const std::string s = t.row(r); s.starts_with("| P")) return std::atoi(s.c_str() + 3);
            return -1;
        };
        const auto wheel = [](Term& t, int turns) {
            for (int k = 0; k < std::abs(turns); ++k) t.type(turns > 0 ? "\x1b[<64;10;5M" : "\x1b[<65;10;5M");
        };
        wheel(one, 40);
        EXPECT(one.until([&] { return one.screen_has("lines up") && first(one) > 0 && first(one) < 480; }), "the first didn't scroll:\n%s", one.screen_text().c_str());
        one.drain(500);
        two.drain(100);
        const int at_one = first(one);
        // the other one's first turns: from its bottom, not to the top
        wheel(two, 2);
        EXPECT(two.until([&] { return two.screen_has("lines up"); }), "the second didn't scroll:\n%s", two.screen_text().c_str());
        two.drain(600);
        one.drain(200);
        EXPECT(first(two) > 485, "scrolling the second terminal jumped, to P%d:\n%s", first(two), two.screen_text().c_str());
        EXPECT(std::abs(first(one) - at_one) <= 1, "scrolling the second terminal moved the first from P%d to P%d:\n%s", at_one, first(one), one.screen_text().c_str());
        wheel(two, 60);
        two.drain(500);
        const int at_two = first(two);
        EXPECT(at_two > 110 && at_two < 485, "the second is at P%d:\n%s", at_two, two.screen_text().c_str());
        for (int k = 0; k < 4; ++k) {  // turn about
            Term& t = k % 2 ? two : one;
            Term& still = k % 2 ? one : two;
            const auto rows = [](const Term& s) {  // (not the first, whose pill says there is more, nor the bar)
                std::string all;
                for (int r = 1; r < s.rows() - 1; ++r) all += s.row(r) + '\n';
                return all;
            };
            const std::string was = rows(still);
            wheel(t, 1);
            t.drain(500);
            wheel(t, -1);
            t.drain(500);
            still.drain(200);
            EXPECT(rows(still) == was, "turn %d: the terminal nobody touched was drawn anew:\n%s\nwas:\n%s", k, rows(still).c_str(), was.c_str());
            EXPECT(std::abs(first(one) - at_one) <= 1, "turn %d: the first went from P%d to P%d:\n%s", k, at_one, first(one), one.screen_text().c_str());
            EXPECT(std::abs(first(two) - at_two) <= 1, "turn %d: the second went from P%d to P%d:\n%s", k, at_two, first(two), two.screen_text().c_str());
        }
        // Live view: turn about again, now together
        set_config("general { mode fullscreen }\nmouse { live_view on }\n");
        one.drain(1200), two.drain(1200);  // (the file is looked at every second)
        for (int k = 0; k < 4; ++k) {
            Term& t = k % 2 ? two : one;
            Term& o = k % 2 ? one : two;
            const int from = first(t);
            wheel(t, 4);
            t.drain(700), o.drain(400);
            EXPECT(first(t) < from && first(t) > from - 12, "live view, turn %d: from P%d to P%d:\n%s", k, from, first(t), t.screen_text().c_str());
            EXPECT(std::abs(first(o) - first(t)) <= 3, "live view, turn %d: one is at P%d, the other at P%d:\n%s\n%s", k, first(t), first(o), t.screen_text().c_str(), o.screen_text().c_str());
        }
        for (Term* t : {&one, &two}) {
            t->type(kPrefix);
            t->type("d");
            EXPECT(t->until([&] { return t->exited(); }), "detach should end it");
        }
        close_window("turns");
        set_config("");
    }

    if (want("live view: fullscreen terminals on one tab scroll together when it's on, each on its own when it's off")) {
        section("live view: fullscreen terminals on one tab scroll together when it's on, each on its own when it's off");
        set_config("general { mode fullscreen }\nmouse { live_view on }\n");
        Term one({zero_bin(), "open", "live"}, 100, 30);
        EXPECT(one.wait_text("$"), "no prompt");
        one.type("for i in $(seq 100 499); do echo LV-$i; done\r");
        EXPECT(one.until([&] { return one.screen_has("LV-499"); }), "no output");
        Term two({zero_bin(), "open", "live"}, 80, 22);
        EXPECT(two.until([&] { return two.screen_has("LV-499"); }), "the second terminal doesn't show the tab");
        two.drain(300);
        const auto wheel = [](Term& t, int turns) {
            for (int k = 0; k < std::abs(turns); ++k) t.type(turns > 0 ? "\x1b[<64;10;5M" : "\x1b[<65;10;5M");
        };
        const auto last = [](const Term& t) { return t.row(t.rows() - 2); };  // (the row over the bar)
        const auto up = [](const Term& t) { return t.screen_has("lines up"); };
        const auto both = [&](const std::function<bool()>& f) {  // (each reads its own output)
            return one.until([&] { two.drain(10); return f(); });
        };
        // (the same lines, from the top or the bottom: the taller one shows more of them)
        const auto together = [&] { return up(one) && up(two) && last(two).starts_with("LV-") && one.screen_has(last(two)) && !one.screen_has("LV-499"); };
        wheel(one, 20);
        EXPECT(both(together), "the second didn't follow the first:\n%s\n%s", one.screen_text().c_str(), two.screen_text().c_str());
        one.drain(200), two.drain(200);
        EXPECT(together(), "they didn't stay together: '%s' '%s'", last(one).c_str(), last(two).c_str());
        EXPECT(one.screen_has("60 of"), "the first isn't where it scrolled to:\n%s", one.screen_text().c_str());
        // the other way, from there
        const std::string was = last(one);
        wheel(two, 5);
        EXPECT(both([&] { return together() && last(one) != was; }), "the first didn't follow the second:\n%s\n%s", one.screen_text().c_str(), two.screen_text().c_str());
        one.drain(200), two.drain(200);
        // live again, both: esc in one, the bottom in the other, typing
        one.type("\x1b");
        EXPECT(both([&] { return !up(one) && !up(two); }), "esc in one left the other scrolled:\n%s", two.screen_text().c_str());
        wheel(two, 3);
        EXPECT(both([&] { return up(one) && up(two); }), "the first didn't follow");
        one.drain(200), two.drain(200);
        wheel(two, -3);
        EXPECT(both([&] { return !up(one) && !up(two); }), "the bottom in one left the other scrolled:\n%s", one.screen_text().c_str());
        wheel(one, 3);
        EXPECT(both([&] { return up(one) && up(two); }), "the second didn't follow");
        one.drain(200), two.drain(200);
        one.type("echo TYPED-$((40+2))\r");
        EXPECT(both([&] { return !up(one) && !up(two) && one.screen_has("TYPED-42") && two.screen_has("TYPED-42"); }), "typing in one left the other scrolled:\n%s", two.screen_text().c_str());
        // away to another tab and back: where the tab is read
        wheel(two, 10);
        EXPECT(both(together), "the first didn't follow");
        one.drain(200), two.drain(200);
        const std::string there = last(two);
        one.type(kPrefix);
        one.type("c");  // (the other goes along, as ever)
        EXPECT(both([&] { return !one.screen_has("LV-") && !two.screen_has("LV-"); }), "no new tab");
        one.drain(300), two.drain(900);
        EXPECT(!up(one) && !up(two), "a new tab came up scrolled");
        one.type(kPrefix);
        one.type("p");
        EXPECT(both([&] { return together() && last(two) == there; }), "back on the tab, not where it is read:\n%s\n%s", one.screen_text().c_str(), two.screen_text().c_str());
        two.type("\x1b");
        EXPECT(both([&] { return !up(one) && !up(two); }), "esc left the other scrolled");
        // two frames, one above the other: each is scrolled on its own, on both terminals
        one.type(kPrefix);
        one.type("-");
        EXPECT(both([&] { return one.bar().find("⊞2") != std::string::npos && two.bar().find("⊞2") != std::string::npos; }), "no split:\n%s", one.screen_text().c_str());
        one.drain(300), two.drain(300);
        one.type("for i in $(seq 100 299); do echo DN-$i; done\r");
        EXPECT(both([&] { return one.screen_has("DN-299") && two.screen_has("DN-299"); }), "no output in the lower frame");
        one.drain(200), two.drain(200);
        const auto shows = [](const Term& t, const char* tag) {  // the first line of it on screen
            for (int r = 0; r < t.rows() - 1; ++r)
                if (const std::string s = t.row(r); s.starts_with(tag)) return std::atoi(s.c_str() + 3);
            return -1;
        };
        wheel(one, 10);  // (over the upper one)
        EXPECT(both([&] { return shows(one, "LV-") > 0 && shows(one, "LV-") < 475 && std::abs(shows(one, "LV-") - shows(two, "LV-")) <= 8; }),
               "the upper frame didn't follow:\n%s\n%s", one.screen_text().c_str(), two.screen_text().c_str());
        one.drain(200), two.drain(200);
        EXPECT(one.screen_has("DN-299"), "the lower frame moved with it");
        const int upper = shows(one, "LV-");
        for (int k = 0; k < 5; ++k) one.type("\x1b[<64;10;25M");  // (the lower one)
        EXPECT(both([&] { return !one.screen_has("DN-299") && !two.screen_has("DN-299") && shows(two, "DN-") > 0; }), "the lower frame didn't follow:\n%s\n%s", one.screen_text().c_str(), two.screen_text().c_str());
        one.drain(200), two.drain(200);
        EXPECT(shows(one, "LV-") == upper, "the upper frame left its place: LV-%d, now LV-%d", upper, shows(one, "LV-"));
        // (the shorter terminal has only the end of the upper frame now: those lines)
        EXPECT(shows(two, "LV-") >= upper && shows(two, "LV-") <= upper + 13, "the upper frame is at LV-%d in one, LV-%d in the other:\n%s", upper, shows(two, "LV-"), two.screen_text().c_str());
        one.type("\x1b");
        EXPECT(both([&] { return one.screen_has("DN-299") && two.screen_has("DN-299") && shows(one, "LV-") != upper && shows(two, "LV-") > upper + 13; }), "esc left a frame scrolled:\n%s", two.screen_text().c_str());
        one.drain(200), two.drain(200);
        one.type("exit\r");
        EXPECT(both([&] { return one.bar().find("⊞2") == std::string::npos && two.bar().find("⊞2") == std::string::npos; }), "the frame didn't close");
        one.drain(300), two.drain(300);
        // off, while they run: each on its own
        set_config("general { mode fullscreen }\nmouse { live_view off }\n");
        one.drain(1200), two.drain(1200);  // (the file is looked at every second)
        wheel(one, 5);
        EXPECT(both([&] { return up(one); }), "no history");
        one.drain(300), two.drain(300);
        EXPECT(!up(two), "off, and the second followed");
        wheel(two, 9);
        EXPECT(both([&] { return up(two); }), "no history");
        one.drain(300), two.drain(300);
        EXPECT(up(one) && last(one) != last(two), "off, and the first followed");
        for (Term* t : {&one, &two}) {
            t->type(kPrefix);
            t->type("d");
            EXPECT(t->until([&] { return t->exited(); }), "detach should end it");
        }
        close_window("live");
        set_config("");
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
        // the terminal in use leaves: the tab keeps its size (where you worked
        // last); the one left mirrors it until it's used
        big.type("clear; stty size\r");
        EXPECT(big.until([&] { return big.screen_has("29 100"); }), "typing didn't give the tab the big terminal's size again");
        big.type(kPrefix);
        big.type("d");
        EXPECT(big.until([&] { return big.exited(); }), "didn't detach");
        EXPECT(small.until([&] { return small.bar().find("↕ 100×29 · size kept") != std::string::npos; }), "the size went to the terminal that's left: '%s'", small.bar().c_str());
        small.type("clear; stty size\r");
        EXPECT(small.until([&] { return small.screen_has("15 70"); }), "typing in the terminal that's left didn't give the tab its size");
        small.type(kPrefix);
        small.type("d");
        EXPECT(small.until([&] { return small.exited(); }), "didn't detach");
        close_window("sizes");
    }

    if (want("two terminals taking turns: each one's scrollback has every line once")) {
        section("two terminals taking turns: each one's scrollback has every line once");
        // how often `line` is in t's scrollback and on its screen
        const auto times = [](const Term& t, const std::string& line) {
            int n = 0;
            for (std::int64_t r = 0; r < t.model_top() + t.bar_row(); ++r) n += t.line(r) == line;
            return n;
        };
        const auto every = [&](const Term& t, const std::string& tag, int count, const char* who) {
            for (int i = 1; i <= count; ++i) {
                const int n = times(t, tag + std::to_string(i));
                EXPECT(n == 1, "%s has %s%d %d times", who, tag.c_str(), i, n);
                if (n != 1) break;
            }
        };
        Term big({zero_bin(), "open", "turns"}, 100, 30);
        EXPECT(big.wait_text("$"), "no prompt");
        big.drain(200);
        Term small({zero_bin(), "open", "turns"}, 60, 16);
        EXPECT(small.wait_text("$"), "no prompt in the second terminal");
        small.drain(200);
        const auto print = [&](Term& t, const std::string& tag) {
            t.type("for i in $(seq 1 45); do echo " + tag + "$i; done; echo wide; printf 'w%.0s' $(seq 1 150); echo; echo end-" + tag + "\r");
            for (Term* o : {&big, &small}) EXPECT(o->until([&] { return o->count_rows("end-" + tag) >= 1 && o->row(o->bar_row() - 1).starts_with("$"); }), "%s didn't show the end", tag.c_str());
            big.drain(150), small.drain(150);
        };
        print(big, "a");
        print(small, "b");
        EXPECT(small.bar().find("another terminal") == std::string::npos, "the terminal in use is told another one is: '%s'", small.bar().c_str());
        print(big, "c");
        EXPECT(big.bar().find("another terminal is in use") == std::string::npos, "the terminal in use is told another one is: '%s'", big.bar().c_str());
        for (const char* tag : {"a", "b", "c"}) every(big, tag, 45, "the big terminal");
        print(small, "d");
        for (const char* tag : {"b", "c", "d"}) every(small, tag, 45, "the small terminal");
        // a full-screen program started in one and left from the other: the
        // shell goes on under its command, and both terminals are off the
        // alternate screen when they're used
        big.type("printf '\\033[?1049h\\033[HFULL-SCREEN'; read -r x; printf '\\033[?1049l'\r");
        for (Term* t : {&big, &small})
            EXPECT(t->until([&] { return t->screen_has("FULL-SCREEN") && !t->screen_has("end-d"); }), "the full-screen program didn't start");
        EXPECT(big.on_alt(), "the full-screen program isn't on the alternate screen where it was started");
        small.type("\r");
        EXPECT(small.until([&] { return !small.on_alt() && small.row(small.bar_row() - 1).starts_with("$"); }), "the small terminal doesn't show the shell again");
        print(big, "e");
        EXPECT(!big.on_alt(), "the big terminal is still on the alternate screen");
        for (const char* tag : {"c", "d", "e"}) every(big, tag, 45, "the big terminal, after a full-screen program");
        print(small, "f");
        for (const char* tag : {"d", "e", "f"}) every(small, tag, 45, "the small terminal, after a full-screen program");
        for (Term* t : {&big, &small}) {
            t->type(kPrefix);
            t->type("d");
            EXPECT(t->until([&] { return t->exited(); }), "didn't detach");
        }
        close_window("turns");
    }

    if (want("a terminal that stops reading holds up nothing but itself")) {
        section("a terminal that stops reading holds up nothing but itself");
        Term used({zero_bin(), "open", "deaf"}, 100, 30);
        EXPECT(used.wait_text("$"), "no prompt");
        used.drain(200);
        Term same({zero_bin(), "open", "deaf"}, 100, 30), small({zero_bin(), "open", "deaf"}, 60, 16);
        for (Term* t : {&same, &small}) {
            EXPECT(t->wait_text("$"), "no prompt");
            t->drain(200);
        }
        used.type("echo in-use\r");
        for (Term* t : {&used, &same, &small}) EXPECT(t->until([&] { return t->count_rows("in-use") >= 2; }), "not on every terminal");
        const auto flood = [&](const char* end) {
            const auto t0 = steady_clock::now();
            used.type(std::string("seq -f 'line %g of a long log, printed while two terminals do not read a byte of it' 1 60000; echo ") + end + "\r");
            EXPECT(used.until([&] { return used.row(used.bar_row() - 2).starts_with(end); }, 30000), "terminals that stopped reading held up the one in use");
            return static_cast<long long>(duration_cast<milliseconds>(steady_clock::now() - t0).count());
        };
        const auto all_read = flood("ALL-READ");
        for (Term* t : {&same, &small}) EXPECT(t->until([&] { return t->row(t->bar_row() - 2).starts_with("ALL-READ"); }, 15000), "it doesn't show the end");
        same.deaf(true), small.deaf(true);
        const auto two_deaf = flood("THE-END");
        std::printf("    60000 lines: %lld ms with every terminal reading, %lld ms with two that don't\n", all_read, two_deaf);
        same.deaf(false), small.deaf(false);
        used.type("echo caught-up\r");
        for (Term* t : {&used, &same, &small})
            EXPECT(t->until([&] { return t->row(t->bar_row() - 2).starts_with("caught-up"); }, 15000), "a terminal that reads again doesn't show the tab as it is:\n%s", t->screen_text().c_str());
        for (Term* t : {&small, &same, &used}) {
            t->type(kPrefix);
            t->type("d");
            EXPECT(t->until([&] { return t->exited(); }), "didn't detach");
        }
        close_window("deaf");
    }

    if (want("ten terminals on one window, one on a slow link: a key shows on all, a flood holds up none, nobody's keys are lost")) {
        section("ten terminals on one window, one on a slow link: a key shows on all, a flood holds up none, nobody's keys are lost");
        std::vector<std::unique_ptr<Term>> ts;
        const auto sit = [&](int cols, int rows) -> Term& {
            Term& t = *ts.emplace_back(std::make_unique<Term>(std::vector<std::string>{zero_bin(), "open", "crowd"}, cols, rows));
            EXPECT(t.wait_text("$"), "no prompt");
            t.drain(100);
            return t;
        };
        Term& used = sit(100, 30);
        Term& same = sit(100, 30);
        Term& small = sit(70, 16);
        for (int k = 0; k < 3; ++k) sit(100, 30), sit(80 + k, 20 + k);
        Term& phone = sit(60, 16);
        const auto on_all = [&](const std::string& text, int ms) {
            for (auto& t : ts)
                EXPECT(t->until([&] { return t->row(t->bar_row() - 2).starts_with(text); }, ms), "a terminal of %d rows doesn't show %s:\n%s", t->rows(),
                       text.c_str(), t->screen_text().c_str());
        };
        used.type("echo READY\r");
        on_all("READY", 8000);
        // a key, at a person's pace: when it is on the terminal it was typed in,
        // on another of its size, on a smaller one
        std::array<std::vector<double>, 3> took;
        const std::array<Term*, 3> seen{&used, &same, &small};
        std::string line = "$ ";
        for (int k = 0; k < 40; ++k) {
            used.drain(45);
            line += static_cast<char>('a' + k % 26);
            std::array<bool, 3> has{};
            const auto t0 = steady_clock::now();
            used.type(line.substr(line.size() - 1));
            const auto all = [&] {
                for (std::size_t i = 0; i < seen.size(); ++i)
                    if (!has[i] && seen[i]->row(seen[i]->model_cursor_row()) == line) {
                        has[i] = true;
                        took[i].push_back(duration<double, std::milli>(steady_clock::now() - t0).count());
                    }
                return has[0] && has[1] && has[2];
            };
            const auto deadline = t0 + milliseconds(2000);
            while (!all() && steady_clock::now() < deadline) used.pump(1);
            EXPECT(all(), "key %d isn't on every terminal", k);
        }
        for (auto& v : took) std::sort(v.begin(), v.end());
        if (!took[0].empty() && !took[1].empty() && !took[2].empty())
            std::printf("    a key, ten terminals: p50 %.2f ms where it's typed, %.2f ms on another of its size, %.2f ms on a smaller one (p95 %.2f, %.2f, %.2f)\n",
                        took[0][took[0].size() / 2], took[1][took[1].size() / 2], took[2][took[2].size() / 2], took[0][took[0].size() * 95 / 100],
                        took[1][took[1].size() * 95 / 100], took[2][took[2].size() * 95 / 100]);
        used.type("\x15");
        // a flood, one of them reading 8 kB a second
        phone.link(8000);
        const auto t0 = steady_clock::now();
        used.type("seq -f 'line %g of a long log that ten terminals look at' 1 30000; echo THE-END\r");
        EXPECT(used.until([&] { return used.row(used.bar_row() - 2).starts_with("THE-END"); }, 20000), "the flood never ended where it was started");
        const auto here = duration_cast<milliseconds>(steady_clock::now() - t0).count();
        EXPECT(phone.until([&] { return phone.row(phone.bar_row() - 2).starts_with("THE-END"); }, 20000), "the one on a slow link doesn't show the end:\n%s",
               phone.screen_text().c_str());
        std::printf("    30000 lines, ten terminals: %lld ms where it's run, %lld ms on the slow link\n", static_cast<long long>(here),
                    static_cast<long long>(duration_cast<milliseconds>(steady_clock::now() - t0).count()));
        phone.link(0);
        on_all("THE-END", 10000);
        // three type at once, in terminals of two sizes: every key gets there
        for (int k = 0; k < 15; ++k) {  // (45 keys: they fit on the narrowest)
            used.type("x"), small.type("y"), same.type("z");
            used.drain(15);
        }
        const auto typed = [&](Term& t) {
            const std::string r = t.row(t.model_cursor_row());
            return std::ranges::count(r, 'x') == 15 && std::ranges::count(r, 'y') == 15 && std::ranges::count(r, 'z') == 15;
        };
        for (auto& t : ts) EXPECT(t->until([&] { return typed(*t); }), "keys were lost: '%s'", t->row(t->model_cursor_row()).c_str());
        used.type("\x15");
        ts.clear();
        close_window("crowd");
    }

    if (want("zero restart-server with two terminals on two tabs of a window: each is back on its own, at its size")) {
        section("zero restart-server with two terminals on two tabs of a window: each is back on its own, at its size");
        Term a({zero_bin(), "open", "apart"}, 100, 30);
        EXPECT(a.wait_text("$"), "no prompt");
        Term b({zero_bin(), "open", "apart"}, 90, 24);
        EXPECT(b.wait_text("$"), "no prompt in the second terminal");
        b.drain(300);
        b.type(kPrefix);
        b.type("c");
        EXPECT(b.until([&] { return b.bar().find("2 ") != std::string::npos; }), "no second tab");
        a.type("echo ON-ONE\r");  // (typed in at once: it stays on the first tab)
        EXPECT(a.until([&] { return a.count_rows("ON-ONE") >= 2; }), "what was typed in the first terminal isn't there:\n%s", a.screen_text().c_str());
        b.type("echo ON-TWO\r");
        EXPECT(b.until([&] { return b.count_rows("ON-TWO") >= 2; }), "what was typed in the second terminal isn't there");
        a.drain(700);
        EXPECT(a.screen_has("ON-ONE") && !a.screen_has("ON-TWO") && !b.screen_has("ON-ONE"), "the two terminals aren't on two tabs");
        std::string out;
        run_zero({"restart-server"}, &out);
        EXPECT(out.find("zero restarted") != std::string::npos, "restart-server said: %s", out.c_str());
        for (Term* t : {&a, &b}) EXPECT(t->until([&] { return t->bar().find("nothing lost") != std::string::npos; }, 8000), "it didn't come back: '%s'", t->bar().c_str());
        a.drain(500);
        EXPECT(a.screen_has("ON-ONE") && !a.screen_has("ON-TWO"), "the first terminal isn't back on its tab:\n%s", a.screen_text().c_str());
        EXPECT(b.screen_has("ON-TWO") && !b.screen_has("ON-ONE"), "the second terminal isn't back on its tab:\n%s", b.screen_text().c_str());
        a.type("stty size\r"), b.type("stty size\r");
        EXPECT(a.until([&] { return a.screen_has("29 100"); }), "the first tab isn't its terminal's size:\n%s", a.screen_text().c_str());
        EXPECT(b.until([&] { return b.screen_has("23 90"); }), "the second tab isn't its terminal's size:\n%s", b.screen_text().c_str());
        for (Term* t : {&a, &b}) {
            t->type(kPrefix);
            t->type("d");
            EXPECT(t->until([&] { return t->exited(); }), "didn't detach");
        }
        close_window("apart");
    }

    if (want("a terminal that comes while the server restarts, or can't answer yet, gets in")) {
        section("a terminal that comes while the server restarts, or can't answer yet, gets in");
        run_zero({"new", "-d", "arrive"});
        // the server restarts again and again...
        const pid_t again = ::fork();
        if (again == 0) {
            ::setenv("ZERO_SOCKET", (sock_dir + "/sock").c_str(), 1);
            ::setenv("HOME", sock_dir.c_str(), 1);
            const int dn = ::open("/dev/null", O_RDWR);
            ::dup2(dn, 0), ::dup2(dn, 1), ::dup2(dn, 2);
            ::execl("/bin/sh", "sh", "-c", "while :; do \"$0\" restart-server; done", zero_bin().c_str(), static_cast<char*>(nullptr));
            ::_exit(127);
        }
        for (int k = 0; k < 25; ++k) {  // ...and terminals come at any moment of it
            Term t({zero_bin(), "open", "arrive"}, 80, 20);
            EXPECT(t.until([&] { return t.exited() || t.bar().find("arrive") != std::string::npos; }, 20000) && !t.exited(),
                   "terminal %d didn't get in:\n%s", k, t.screen_text().c_str());
            if (t.exited()) break;
            std::string got;
            run_zero({"ls"}, &got);
            EXPECT(got.find("arrive") != std::string::npos, "zero ls %d wasn't answered:\n%s", k, got.c_str());
        }
        ::kill(again, SIGKILL);
        ::waitpid(again, nullptr, 0);
        std::string ls;
        run_zero({"ls"}, &ls);
        EXPECT(ls.find("arrive") != std::string::npos && ls.find("arrive") == ls.rfind("arrive"), "the window isn't there once:\n%s", ls.c_str());
        // a server that can't answer for longer than one try waits (a machine short of memory)
        const auto signal_server = [](int sig) {
            for (const auto& p : processes())
                if (p.cmd.find(std::string("\0server", 7)) != std::string::npos && p.env.find("ZERO_SOCKET=" + sock_dir + "/sock" + '\0') != std::string::npos) ::kill(p.pid, sig);
        };
        signal_server(SIGSTOP);
        {
            Term t({zero_bin(), "open", "arrive"}, 80, 20);
            const bool waits = t.until([&] { return t.exited() || t.screen_has("waiting for zero"); }, 8000) && !t.exited();
            signal_server(SIGCONT);
            EXPECT(waits, "it gave up on a server that is there:\n%s", t.screen_text().c_str());
            EXPECT(t.until([&] { return t.bar().find("arrive") != std::string::npos; }, 8000), "it didn't get in once the server answered:\n%s", t.screen_text().c_str());
        }
        close_window("arrive");
    }

    if (!skip("many tabs, much output")) {
        section("the last tab closes and `zero` comes right after: a fresh server answers, never the one going");
        for (int k = 0; k < 20; ++k) {
            run_zero({"new", "-d", "brief", "--", "sh", "-c", "exec sleep 30"});
            close_window("brief");
            std::string out;
            run_zero({"new", "-d", "next", "--", "sh", "-c", "exec sleep 30"}, &out);
            EXPECT(out.find("closed the connection") == std::string::npos && out.find("opened window next") != std::string::npos,
                   "round %d: a `zero` right after the last tab closed was dropped:\n%s", k, out.c_str());
            close_window("next");
        }
        // ...and brings back nothing you closed, though a save was still being written as the last window went
        for (int k = 0; k < 10; ++k) {
            run_zero({"new", "-d", "big", "--", "sh", "-c", "seq -f 'line %g of a long build log' 9000; exec sleep 30"});
            for (int i = 0; i < 300; ++i) {  // (saved: in the file the next server reads)
                std::ifstream f(sock_dir + "/sock.state", std::ios::binary);
                if (std::string(std::istreambuf_iterator<char>(f), {}).find("big") != std::string::npos) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            run_zero({"new", "-d", "two", "--", "sh", "-c", "exec sleep 30"});
            run_zero({"close", "big"});
            run_zero({"close", "two"});
            run_zero({"new", "-d", "next", "--", "sh", "-c", "exec sleep 30"});
            std::string out;
            run_zero({"ls"}, &out);
            EXPECT(out.find("next") != std::string::npos && out.find("big") == std::string::npos && out.find("two") == std::string::npos,
                   "round %d: a window closed for good came back:\n%s", k, out.c_str());
            close_window("big");
            close_window("two");
            close_window("next");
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
        close_window("scale");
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

    if (want("hardened: a tab has your umask, a paste is never the menu's keys, a folder's name is never an escape, more frames than rows, a damaged save is kept")) {
        section("hardened: a tab has your umask, a paste is never the menu's keys, a folder's name is never an escape, more frames than rows, a damaged save is kept");
        const mode_t was = ::umask(027);  // (this terminal's: the server's own is a daemon's, 077)
        {
            Term p({zero_bin(), "open", "hard"}, 100, 30);
            EXPECT(p.wait_text("$"), "no prompt");
            p.type("echo UMASK-$(umask)\r");
            EXPECT(p.until([&] { return p.screen_has("UMASK-0027"); }), "a tab's shell doesn't have its terminal's umask");
            if (!p.screen_has("UMASK-0027")) p.dump();
            // a second tab, something running in it, the menu open: what's
            // pasted there is text -- never its keys (x closes a tab, y says yes)
            p.type(kPrefix);
            p.type("c");
            EXPECT(p.until([&] { return p.bar().find("2 ") != std::string::npos; }), "no second tab");
            p.type("sleep 300\r");
            p.drain(1500);  // (zero looks at what runs in each shell every 600 ms)
            p.type(kPrefix);
            p.type("s");
            p.drain(500);
            p.type("\x1b[200~xy\x1b[201~");
            p.drain(500);
            p.type("\x1b");
            p.drain(300);
            if (p.screen_has("New window")) {  // (the paste went into the menu's filter: the first esc cleared it)
                p.type("\x1b");
                p.drain(300);
            }
            // ...nor the answer to a question: ⌃A x asks (sleep is running), and a pasted y isn't a yes
            p.type(kPrefix);
            p.type("x");
            EXPECT(p.until([&] { return p.screen_has("Keep it open"); }), "⌃A x on a busy tab didn't ask");
            if (!p.screen_has("Keep it open")) p.dump();
            p.type("\x1b[200~y\ry\x1b[201~");
            p.drain(500);
            EXPECT(!p.screen_has("Keep it open"), "a paste left the question standing");
            p.type("\x1b");
            p.drain(300);
            EXPECT(p.bar().find("2 ") != std::string::npos, "a paste closed a tab: '%s'", p.bar().c_str());
            p.type(kPrefix);
            p.type("d");
            EXPECT(p.until([&] { return p.exited(); }), "detach should end it");
        }
        {
            Term p({zero_bin(), "open", "hard"}, 100, 30);
            EXPECT(p.until([&] { return p.bar().find("2 ") != std::string::npos; }), "a paste into the menu closed a tab: '%s'", p.bar().c_str());
            // (the tab shown is the one with sleep in it: its terminal is this
            // client's to type into directly.) A switch and what's typed right
            // behind it, in one read: the keys are the new tab's
            p.drain(400);
            p.type(std::string(kPrefix) + "1echo DIRECT-$((40+2))\r");
            EXPECT(p.until([&] { return p.screen_has("DIRECT-42"); }), "keys typed right behind a tab switch went to the tab just left");
            if (!p.screen_has("DIRECT-42")) p.dump();
            p.drain(400);
            // a program names its folder (OSC 7), with an escape sequence in the
            // name (a clipboard write, OSC 52): a frame's title shows the name,
            // and the sequence never reaches the terminal
            p.type("printf '\\033]7;file:///tmp/%%1b]52;c;WkVS''TyE=%%07\\a'\r");
            p.drain(400);
            p.clear_raw();
            p.type(kPrefix);
            p.type("-");
            EXPECT(p.until([&] { return p.on_alt() && p.bar().find("⊞2") != std::string::npos; }), "no split");
            EXPECT(p.until([&] { return p.screen_has("]52;c;WkVSTyE="); }), "the frame's title doesn't show the folder's name");
            EXPECT(p.raw().find("\x1b]52;c;WkVSTyE=") == std::string::npos, "a folder's name reached the terminal as an escape sequence");
            // more frames than a short terminal has rows for, then everything
            // that draws them: the menu's preview, the list, a click past the edge
            for (int k = 0; k < 2; ++k) {
                p.type(kPrefix);
                p.type("-");
                p.drain(500);
            }
            EXPECT(p.until([&] { return p.bar().find("⊞4") != std::string::npos; }), "no four frames: '%s'", p.bar().c_str());
            const auto server_pid = [&] {
                for (const auto& pr : processes())
                    if (pr.pid != ::getpid() && pr.cmd.find("server") != std::string::npos && pr.env.find("ZERO_SOCKET=" + sock_dir + "/sock" + '\0') != std::string::npos)
                        return pr.pid;
                return 0;
            };
            const int server_before = server_pid();
            p.resize(100, 5);
            p.drain(500);
            p.type(kPrefix);
            p.type("s");
            p.drain(700);
            p.type("\x1b");
            p.drain(300);
            p.click(50, 4);
            p.drain(300);
            std::string out;
            run_zero({"ls", "--tsv"}, &out);
            EXPECT(out.find("hard") != std::string::npos && server_before != 0 && server_pid() == server_before,
                   "the server didn't survive frames past the bottom of a 5-row terminal (pid %d, now %d):\n%s", server_before, server_pid(), out.c_str());
            p.resize(100, 30);
            p.drain(300);
            EXPECT(!p.exited(), "the terminal was dropped");
        }
        close_window("hard");
        // a save that can't be read (damaged, or another zero's): kept beside
        // it, never just written over. On a socket of its own: the windows
        // of the sections around this one stay.
        {
            const std::string sock2 = sock_dir + "/sock2";
            setenv_for_terms = {"ZERO_SOCKET=" + sock2};
            const auto read = [](const std::string& path) {
                std::string st;
                if (FILE* f = std::fopen(path.c_str(), "rb")) {
                    char buf[65536];
                    for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) st.append(buf, n);
                    std::fclose(f);
                }
                return st;
            };
            const auto kill_it = [&] {
                for (const auto& pr : processes())
                    if (pr.pid != ::getpid() && pr.cmd.find("server") != std::string::npos && pr.env.find("ZERO_SOCKET=" + sock2 + '\0') != std::string::npos) {
                        ::kill(pr.pid, SIGKILL);
                        for (int i = 0; i < 300 && ::kill(pr.pid, 0) == 0 && !read("/proc/" + std::to_string(pr.pid) + "/cmdline").empty(); ++i)
                            std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    }
            };
            {
                Term w({zero_bin(), "open", "saved"});
                EXPECT(w.wait_text("$"), "no prompt");
                w.type("echo UMASK-$(umask)\r");  // (a server started from this terminal: its shells have its umask from the start)
                EXPECT(w.until([&] { return w.screen_has("UMASK-0027"); }), "a new server's first shell doesn't have the terminal's umask");
                w.type("echo WORTH-KEEPING\r");
                bool on_disk = false;
                for (int i = 0; i < 100 && !on_disk; ++i) {
                    on_disk = read(sock2 + ".state").find("WORTH-KEEPING") != std::string::npos;
                    if (!on_disk) w.pump(50);
                }
                EXPECT(on_disk, "the state was never saved");
                w.type(kPrefix);
                w.type("d");
                w.until([&] { return w.exited(); });
            }
            kill_it();
            std::string st = read(sock2 + ".state");
            EXPECT(st.size() > 16, "no saved state to damage");
            if (st.size() > 16) {
                st[9] = static_cast<char>(st[9] ^ 0x5a);  // (its format's fingerprint: another zero's, as far as this one can tell)
                if (FILE* f = std::fopen((sock2 + ".state").c_str(), "wb")) {
                    std::fwrite(st.data(), 1, st.size(), f);
                    std::fclose(f);
                }
                {
                    Term w({zero_bin(), "open", "fresh"});
                    EXPECT(w.wait_text("$"), "no prompt after a damaged save");
                    w.type(kPrefix);
                    w.type("d");
                    w.until([&] { return w.exited(); });
                }
                EXPECT(read(sock2 + ".state.unread") == st, "a save that couldn't be read wasn't kept beside the new one");
                EXPECT(read(sock2 + ".log").find("couldn't be read") != std::string::npos, "the log doesn't say the save couldn't be read");
            }
            std::string out;
            run_zero({"kill-server"}, &out);
            kill_it();
            setenv_for_terms.clear();
        }
        ::umask(was);
    }

    if (want("after a crash, every window's shell starts in time: keys typed the moment a window opens reach it")) {
        section("after a crash, every window's shell starts in time: keys typed the moment a window opens reach it");
        for (int k = 0; k < 8; ++k) run_zero({"new", "-d", "many" + std::to_string(k)});
        {
            Term w({zero_bin(), "open", "many7"});  // (the most recent)
            EXPECT(w.wait_text("$"), "no prompt");
            w.type(kPrefix);
            w.type("d");
            EXPECT(w.until([&] { return w.exited(); }), "detach should end it");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));  // (saved)
        EXPECT(kill_server_hard(), "couldn't find the server to kill");
        for (int i = 0; i < 100 && kill_server_hard(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        // the oldest window, the moment it's open: typed before its shell could have been started in the background
        Term o({zero_bin(), "open", "many0"});
        o.type("echo FIRST-KEYS-$((6*7))\r");
        EXPECT(o.until([&] { return o.screen_has("FIRST-KEYS-42"); }, 8000), "keys typed as a restored window opened were lost");
        o.type(kPrefix);
        o.type("d");
        EXPECT(o.until([&] { return o.exited(); }), "detach should end it");
        // and every other window's shell came up in the background
        std::this_thread::sleep_for(std::chrono::milliseconds(800));
        std::string out;
        run_zero({"ls", "--tsv"}, &out);
        for (int k = 0; k < 8; ++k) EXPECT(out.find("many" + std::to_string(k)) != std::string::npos, "window many%d didn't come back", k);
        Term l({zero_bin(), "open", "many3"});
        l.type("echo LATE-$((2+2))\r");
        EXPECT(l.until([&] { return l.screen_has("LATE-4"); }, 8000), "a window's shell started in the background doesn't take keys");
        l.type(kPrefix);
        l.type("d");
        EXPECT(l.until([&] { return l.exited(); }), "detach should end it");
        for (int k = 0; k < 8; ++k) run_zero({"close", "many" + std::to_string(k)});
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
            close_window("boot");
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
            EXPECT(w.until([&] { return w.screen_has("windows") && w.screen_has("⚡ main2"); }),
                   "no resume picker for the waiting windows");
            if (std::getenv("ZERO_E2E_DEBUG")) w.dump();
            w.type("\x1b");
            EXPECT(w.until([&] { return !w.screen_has("New window"); }), "esc didn't dismiss the picker");
            w.type(kPrefix);
            w.type("d");
            w.until([&] { return w.exited(); });
        }
        close_window("bg");
        run_zero({"ls"}, &out);
        EXPECT(out.find(" bg ") == std::string::npos, "kill didn't remove:\n%s", out.c_str());
        run_zero({"kill-server"}, &out);
        EXPECT(out.find("zero stopped") != std::string::npos, "kill-server should say it stopped, once it has:\n%s", out.c_str());
    }

    {
        std::error_code ec;  // (the server may be removing its socket right now)
        for (int k = 0; k < 5 && std::filesystem::remove_all(real_dir, ec) == static_cast<std::uintmax_t>(-1); ++k) {}
        std::filesystem::remove(sock_dir, ec);  // (the link)
    }
    const auto ms = duration_cast<milliseconds>(steady_clock::now() - t_start).count();
    std::printf("%s (%lld ms)\n", failures ? "\x1b[31mFAILED\x1b[0m" : "\x1b[32mall e2e checks passed\x1b[0m",
                static_cast<long long>(ms));
    return failures ? 1 : 0;
}
