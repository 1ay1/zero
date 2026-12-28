#pragma once
// zero's view of the OS, every piece of it through maya (maya::platform:
// the pty, the local socket, the session's directories, a detached server).
// No OS header here or in src/sys: zero -> maya -> jaal. Everything that can
// fail returns std::expected with a message; nothing throws.

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <maya/runtime.hpp>

#include "zero/proto/protocol.hpp"

namespace zero::sys {

using Error = std::string;
template <class T> using Result = std::expected<T, Error>;

/// A process id: what a pty's shell, its foreground job and the server are.
/// Only for naming them (titles, logs): never for signalling one.
using Pid = std::int64_t;

/// "what: why" for an error maya reported (any {code, what} error).
template <class E>
[[nodiscard]] std::string describe(std::string_view what, const E& e) {
    std::string s(what);
    s += ": ";
    s += std::make_error_code(e.code).message();
    if (!e.what.empty()) {
        s += " (";
        s += e.what;
        s += ")";
    }
    return s;
}

// ── pty ───────────────────────────────────────────────────────────────────

struct SpawnSpec {
    std::vector<std::string> argv;  // empty: the user's login shell
    std::string cwd;
    proto::Size size{};
    std::vector<std::string> env;   // extra KEY=VALUE pairs
    // The environment of the terminal it's for (terminal_env), `env` over it;
    // empty: the server's own.
    std::vector<std::string> base = {};
    // The file mode mask its shell starts with (POSIX umask). -1: the one the
    // server was started from ($ZERO_UMASK), else the server's own.
    int umask = -1;
};

using Pty = maya::platform::native_pty;

/// Windows: host tabs in the OpenConsole zero carries (src/sys/conpty.cpp),
/// not the inbox conhost, which keeps colour queries to itself. Once; before
/// the first spawn (spawn_pty does it). Elsewhere, and ZERO_CONPTY=inbox: nothing.
void use_bundled_conpty();

/// A shell on a fresh pty, its output non-blocking.
[[nodiscard]] Result<Pty> spawn_pty(const SpawnSpec& spec);
/// This process's file mode mask (POSIX umask); -1 where there is none (Windows).
[[nodiscard]] int current_umask() noexcept;
/// Across a hand-off (POSIX: the server execs another zero and keeps its
/// shells' terminals): give a pty's terminal up as a descriptor, and take
/// one back. Not available where can_hand_over() is false.
[[nodiscard]] int release_pty(Pty& pty) noexcept;
[[nodiscard]] Result<Pty> adopt_pty(int fd, Pid pid);
/// The name of the program in front on `pty` ("vim", "cargo"), or "".
[[nodiscard]] std::string foreground_name(const Pty& pty);
/// Its working directory, or "".
[[nodiscard]] std::string foreground_cwd(const Pty& pty);
/// A process's working directory, or "".
[[nodiscard]] std::string process_cwd(Pid pid);

// ── paths ─────────────────────────────────────────────────────────────────

/// $ZERO_SOCKET, else the runtime dir's zero/default.sock (made private).
[[nodiscard]] Result<std::string> socket_path();
[[nodiscard]] std::string log_path();
[[nodiscard]] std::string self_exe();
/// Where zero keeps its state: $XDG_STATE_HOME/zero (~/.local/state/zero),
/// %LOCALAPPDATA%\zero on Windows.
[[nodiscard]] std::string state_dir();
/// Shell integration (src/sys/shell_hooks.cpp): the files bash's, zsh's and fish's
/// hooks live in, written once at start; and how a tab's shell is started to
/// get them (its `argv`, empty for your login shell, and its environment) --
/// nothing changes for anything but a plain bash, zsh or fish.
void write_shell_hooks();
void add_shell_hooks(SpawnSpec& spec);
/// The environment (src/sys/session_env.cpp). This process's, as a tab's shell
/// should have it: KEY=VALUE, less a shell's own and zero's (empty on Windows).
[[nodiscard]] std::vector<std::string> terminal_env();
/// Does it name where you sit -- the display, the login session, the
/// terminal? Those a running shell is told again when you move.
[[nodiscard]] bool is_session_var(std::string_view name);
/// `env`'s session variables as the shells' hooks read them: a line
/// `__zero_env NAME 'value'` each, no value for one that isn't there. `told`:
/// every name ever told, kept from call to call.
[[nodiscard]] std::string session_script(const std::vector<std::string>& env, std::set<std::string>& told);
/// ...as a file: its first line changes when it does. And where: by the
/// socket ("" on Windows).
[[nodiscard]] std::string session_file(std::string_view script);
[[nodiscard]] std::string session_path();
/// zero's config directory: $XDG_CONFIG_HOME/zero, %APPDATA%\zero.
[[nodiscard]] std::string config_dir();
[[nodiscard]] std::string home_dir();
[[nodiscard]] std::string current_dir();
[[nodiscard]] Pid current_pid() noexcept;
/// Replace `path` with `bytes` atomically, private to the user: on disk
/// before it takes the name (a power cut leaves the old file or the new).
bool write_private(const std::string& path, const std::string& bytes) noexcept;
/// All of the file at `path` (nullopt: it can't be opened); a file renamed,
/// one removed. Paths are UTF-8 everywhere here: these hold to it on Windows
/// too, where fopen and std::ifstream take a string for the ANSI code page's.
[[nodiscard]] std::optional<std::string> read_file(const std::string& path);
bool rename_file(const std::string& from, const std::string& to) noexcept;
bool remove_file(const std::string& path) noexcept;
/// a/b with this OS's separator.
[[nodiscard]] std::string join(const std::string& a, const std::string& b);

// ── the server's socket ───────────────────────────────────────────────────

using Stream = maya::platform::local_stream;
using Listener = maya::platform::local_listener;

/// Listen on `path`, one server per path: a lock beside it held for the
/// server's life, a stale socket (nobody answers) removed first.
[[nodiscard]] Result<Listener> listen_at(const std::string& path);
[[nodiscard]] Result<Stream> connect_at(const std::string& path);
/// Room for a burst of output in flight between server and client (1 MiB
/// each way): fewer wakeups, and a flood never stalls on a full socket.
void bigger_buffers(Stream& s) noexcept;
/// Bytes written to `s` that the other end hasn't read yet (the system's
/// socket buffer holds them); 0 where the system doesn't say.
[[nodiscard]] std::size_t unread(const Stream& s) noexcept;
/// The server's lock (listen_at), released when the server ends. Across a
/// hand-off (POSIX exec) it is handed over as a descriptor.
[[nodiscard]] int server_lock_fd() noexcept;
void adopt_server_lock(int fd) noexcept;
/// Let it go: the server is ending, and the next one may start now.
void release_server_lock() noexcept;
/// A server that was exec'd into and can't read what it was handed: close
/// every descriptor that came with the exec (the socket, its lock, the
/// shells' terminals), so it can start as any server does. Before it opens
/// anything of its own. (Windows: nothing comes with a new process.)
void drop_inherited() noexcept;
/// Take the lock for `path` (false: someone else holds it).
bool take_server_lock(const std::string& path);
/// Start a server if none answers, and connect to it.
[[nodiscard]] Result<Stream> connect_or_spawn_server();
/// A connection to the server, greeted: started if none runs; another
/// version's asked to hand its windows over to this binary first (they and
/// their programs stay). Ready for frames. One that is there but slow to
/// answer is waited for, and that said on stderr -- not when `quiet` (the
/// terminal is raw already).
[[nodiscard]] Result<Stream> connect_server(bool quiet = false);
/// What a command that needs your windows says when zero isn't running.
inline constexpr std::string_view kNotRunning = "no windows: zero isn't running";
/// Ask the server on `path` to restart as this binary, keeping every window
/// and program; returns once it answers as this version.
[[nodiscard]] Result<void> hand_over(const std::string& path);
/// Can a running server hand its windows to another binary here? (It execs
/// itself, keeping its shells' terminals: POSIX. On Windows a server's
/// windows come back from saved state instead.)
[[nodiscard]] bool can_hand_over() noexcept;

/// A handle as the number the hand-off file carries (a descriptor), and
/// back. Only meaningful where can_hand_over().
[[nodiscard]] int handle_number(maya::platform::borrowed_handle h) noexcept;
[[nodiscard]] maya::platform::native_handle native_of(int n) noexcept;

// ── the terminal zero runs in ─────────────────────────────────────────────

/// Is standard stream `which` (0, 1, 2) a terminal?
[[nodiscard]] bool is_terminal(int which) noexcept;
/// The terminal device on standard stream `which` ("/dev/pts/3"), where the
/// system says so (/proc); else "".
[[nodiscard]] std::string tty_name(int which);
[[nodiscard]] proto::Size tty_size(int which) noexcept;
/// One cell of that terminal in pixels, as it says (the window size ioctl);
/// 0 x 0 when it doesn't say.
struct PixelSize { std::uint16_t w = 0, h = 0; };
[[nodiscard]] PixelSize tty_cell_px(int which) noexcept;
/// Tell a shell's terminal how big it is in pixels (cell x cols, cell x rows):
/// what `kitten icat`, chafa and timg read (TIOCGWINSZ) to scale a picture.
/// No-op where the terminal has no such field (Windows).
void set_pty_pixels(Pty& pty, int cols, int rows, PixelSize cell) noexcept;

/// This machine's name, as its shells say it ("" when the system won't say).
[[nodiscard]] std::string host_name();
/// Is `host` -- a file:// URI's, from OSC 7 or a link -- this machine? ""
/// and "localhost" are; a name is when it's this machine's (in any case, with
/// or without its domain). Not knowing our own name, every host is taken as it.
[[nodiscard]] bool same_host(std::string_view host, std::string_view me) noexcept;
[[nodiscard]] bool is_this_host(std::string_view host);

/// Latency probe: with ZERO_LAT_LOG=<dir> set, records `tag` and the
/// monotonic time in ns to <dir>/<pid>.lat (buffered; written at exit). Off:
/// one branch. For tools/latency.py: where a keystroke's time goes.
void lat(const char* tag) noexcept;

// (Raw mode, swallowing in-flight reports and the crash rescue are maya's:
// maya::SharedTty, <maya/runtime.hpp>.)

}  // namespace zero::sys
