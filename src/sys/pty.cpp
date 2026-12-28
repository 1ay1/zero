// The tab's terminal (maya's pty: forkpty / ConPTY), what runs in it, and
// the terminal zero itself runs in.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

#include "zero/sys/sys.hpp"

#if !MAYA_OS_WINDOWS
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace zero::sys {

namespace mp = maya::platform;

int current_umask() noexcept {
#if MAYA_OS_WINDOWS
    return -1;
#else
    const mode_t m = ::umask(0);  // (there's no asking without setting)
    ::umask(m);
    return static_cast<int>(m);
#endif
}

#if !MAYA_OS_WINDOWS
namespace {
/// The mask of whoever started the server ($ZERO_UMASK, octal), or -1.
int started_umask() noexcept {
    const char* v = std::getenv("ZERO_UMASK");
    if (!v || !*v) return -1;
    char* end = nullptr;
    const long m = std::strtol(v, &end, 8);
    return *end == '\0' && m >= 0 && m <= 0777 ? static_cast<int>(m) : -1;
}
}  // namespace
#endif

Result<Pty> spawn_pty(const SpawnSpec& spec) {
    use_bundled_conpty();
    mp::pty_spec ps;
    ps.argv = spec.argv;
    ps.cwd = spec.cwd;
    ps.cols = spec.size.cols > 0 ? spec.size.cols : 80;
    ps.rows = spec.size.rows > 0 ? spec.size.rows : 24;
    ps.env_is_complete = !spec.base.empty();
    for (const auto* from : {&spec.env, &spec.base})
        for (const auto& kv : *from) {
            const auto eq = kv.find('=');
            if (eq == std::string::npos) continue;
            std::string name = kv.substr(0, eq);
            if (from == &spec.base && std::ranges::any_of(spec.env, [&](const std::string& o) { return o.starts_with(name) && o.size() > eq && o[eq] == '='; })) continue;
            ps.env.emplace_back(std::move(name), kv.substr(eq + 1));
        }
#if !MAYA_OS_WINDOWS
    // The server's own mask is a daemon's (077: what it writes is nobody
    // else's). A shell gets its user's -- the terminal's that asked for the
    // tab, else the one the server was started from -- or every file made in
    // a tab would be private. (Set around the fork: the loop's thread, and
    // whatever else writes meanwhile names its modes.)
    const int um = spec.umask >= 0 && spec.umask <= 0777 ? spec.umask : started_umask();
    const mode_t was = um >= 0 ? ::umask(static_cast<mode_t>(um)) : 0;
#endif
    auto p = Pty::spawn(ps);
#if !MAYA_OS_WINDOWS
    if (um >= 0) ::umask(was);
#endif
    if (!p) return std::unexpected(describe("starting " + (ps.argv.empty() ? mp::default_shell() : ps.argv[0]), p.error()));
    return std::move(*p);
}

int release_pty([[maybe_unused]] Pty& pty) noexcept {
#if MAYA_OS_WINDOWS
    return -1;
#else
    return pty.release();
#endif
}

Result<Pty> adopt_pty([[maybe_unused]] int fd, [[maybe_unused]] Pid pid) {
#if MAYA_OS_WINDOWS
    return std::unexpected(std::string("a terminal can't be handed over on Windows"));
#else
    auto p = mp::posix_pty::adopt(fd, static_cast<int>(pid));
    if (!p) return std::unexpected(describe("adopting a terminal", p.error()));
    return std::move(*p);
#endif
}

std::string foreground_name(const Pty& pty) { return mp::process_name(pty.foreground()); }
std::string foreground_cwd(const Pty& pty) { return mp::process_cwd(pty.foreground()); }
std::string process_cwd(Pid pid) { return pid > 0 ? mp::process_cwd(static_cast<std::uint64_t>(pid)) : std::string{}; }

bool is_terminal(int which) noexcept { return mp::std_is_terminal(which); }

std::string tty_name(int which) {
    std::error_code ec;
    const auto p = std::filesystem::read_symlink("/proc/self/fd/" + std::to_string(which), ec);
    if (ec) return {};
    const std::string s = p.string();
    return s.starts_with("/dev/") ? s : std::string{};
}

proto::Size tty_size(int which) noexcept {
    const auto c = mp::std_terminal_size(which);
    if (c.cols <= 0 || c.rows <= 0) return {};
    return {static_cast<decltype(proto::Size{}.cols)>(c.cols), static_cast<decltype(proto::Size{}.rows)>(c.rows)};
}

PixelSize tty_cell_px(int which) noexcept {
#if MAYA_OS_WINDOWS
    (void)which;
    return {};
#else
    struct winsize ws{};
    if (::ioctl(which, TIOCGWINSZ, &ws) != 0 || ws.ws_col == 0 || ws.ws_row == 0 || ws.ws_xpixel == 0 || ws.ws_ypixel == 0) return {};
    const unsigned w = ws.ws_xpixel / ws.ws_col, h = ws.ws_ypixel / ws.ws_row;
    if (w == 0 || h == 0 || w > 511 || h > 511) return {};
    return {static_cast<std::uint16_t>(w), static_cast<std::uint16_t>(h)};
#endif
}

void set_pty_pixels([[maybe_unused]] Pty& pty, [[maybe_unused]] int cols, [[maybe_unused]] int rows, [[maybe_unused]] PixelSize cell) noexcept {
#if !MAYA_OS_WINDOWS
    if (cell.w == 0 || cell.h == 0 || cols <= 0 || rows <= 0) return;
    const int fd = handle_number(pty.output());
    struct winsize ws{};
    if (fd < 0 || ::ioctl(fd, TIOCGWINSZ, &ws) != 0) return;
    const auto px_w = static_cast<unsigned>(cols) * cell.w, px_h = static_cast<unsigned>(rows) * cell.h;
    if (px_w > 0xFFFF || px_h > 0xFFFF || (ws.ws_xpixel == px_w && ws.ws_ypixel == px_h)) return;  // (the same: no signal for nothing)
    ws.ws_xpixel = static_cast<unsigned short>(px_w);
    ws.ws_ypixel = static_cast<unsigned short>(px_h);
    (void)::ioctl(fd, TIOCSWINSZ, &ws);
#endif
}

std::string host_name() {
#if MAYA_OS_WINDOWS
    const char* n = std::getenv("COMPUTERNAME");
    return n ? n : "";
#else
    char buf[256] = {};
    return ::gethostname(buf, sizeof buf - 1) == 0 ? std::string(buf) : std::string{};
#endif
}

bool same_host(std::string_view host, std::string_view me) noexcept {
    const auto same = [](std::string_view a, std::string_view b) {
        const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i)
            if (lower(a[i]) != lower(b[i])) return false;
        return true;
    };
    const auto bare = [](std::string_view h) { return h.substr(0, h.find('.')); };
    return host.empty() || me.empty() || same(host, "localhost") || same(host, me) || same(bare(host), bare(me));
}

bool is_this_host(std::string_view host) {
    static const std::string me = host_name();
    return same_host(host, me);
}

namespace {
struct LatLog {
    bool on = false;
    std::string path, buf;
    LatLog() {
        if (const char* d = std::getenv("ZERO_LAT_LOG"); d && *d) {
            on = true;
            path = join(d, std::to_string(current_pid()) + ".lat");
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
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count();
    l.buf += tag;
    l.buf += ' ';
    l.buf += std::to_string(static_cast<long long>(ns));
    l.buf += '\n';
    if (l.buf.size() > (1u << 20) - 256) l.flush();
}

}  // namespace zero::sys
