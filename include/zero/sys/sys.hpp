#pragma once
// Thin, typed wrappers over the POSIX calls zero needs. Everything that can
// fail returns std::expected with the errno text; nothing throws.

#include <expected>
#include <string>
#include <sys/socket.h>
#include <sys/types.h>
#include <vector>

#include "zero/core/fd.hpp"
#include "zero/proto/protocol.hpp"

namespace zero::sys {

using Error = std::string;
template <class T> using Result = std::expected<T, Error>;

[[nodiscard]] std::string errno_text(const char* what);

// ── pty ───────────────────────────────────────────────────────────────────

struct Spawned {
    Fd master;
    pid_t pid = -1;
};

struct SpawnSpec {
    std::vector<std::string> argv;  // empty: the user's login shell
    std::string cwd;
    proto::Size size{};
    std::vector<std::string> env;   // extra KEY=VALUE pairs
};

/// fork a child on a fresh pty as session leader with the pty as its
/// controlling terminal. The master is non-blocking and close-on-exec.
[[nodiscard]] Result<Spawned> spawn_pty(const SpawnSpec& spec);
bool set_pty_size(int master, proto::Size size) noexcept;
/// The pty's foreground process group, or -1.
[[nodiscard]] pid_t foreground_pgrp(int master) noexcept;
/// argv[0] of the pty's foreground process ("vim", "cargo"), or "".
[[nodiscard]] std::string foreground_name(int master);
/// A process's working directory, or "".
[[nodiscard]] std::string process_cwd(pid_t pid);
/// The working directory of the pty's foreground process, or "".
[[nodiscard]] std::string foreground_cwd(int master);

// ── paths ─────────────────────────────────────────────────────────────────

/// $ZERO_SOCKET, else $XDG_RUNTIME_DIR/zero/default.sock, else
/// /tmp/zero-$UID/default.sock. The directory is created 0700.
[[nodiscard]] Result<std::string> socket_path();
[[nodiscard]] std::string log_path();
[[nodiscard]] std::string self_exe();

// ── sockets ───────────────────────────────────────────────────────────────

[[nodiscard]] Result<Fd> listen_unix(const std::string& path);
[[nodiscard]] Result<Fd> connect_unix(const std::string& path);
/// Room for a burst of output in flight between server and client (1 MiB
/// each way): fewer wakeups, and a flood never stalls on a full socket.
void bigger_buffers(int fd) noexcept;
/// A close-on-exec unix stream socket (non-blocking if asked), on every OS.
[[nodiscard]] Fd unix_socket(bool nonblocking) noexcept;
/// accept(2) a connection: close-on-exec, non-blocking. -1 on error (errno).
[[nodiscard]] int accept_unix(int listen_fd) noexcept;
/// send(2) flags that never raise SIGPIPE (Linux; macOS sockets get SO_NOSIGPIPE).
#if defined(MSG_NOSIGNAL)
inline constexpr int kSendFlags = MSG_NOSIGNAL;
#else
inline constexpr int kSendFlags = 0;
#endif
/// The lock listen_unix() holds on the server's socket (-1: none), and taking
/// one over across a hand-off (it survives exec when not close-on-exec).
[[nodiscard]] int server_lock_fd() noexcept;
void adopt_server_lock(int fd) noexcept;
/// Connect, starting a server daemon first if none is listening.
[[nodiscard]] Result<Fd> connect_or_spawn_server();
/// A connection to the server, greeted: started if none runs; another
/// version's asked to hand its windows over to this binary first (they and
/// their programs stay). Ready for frames.
[[nodiscard]] Result<Fd> connect_server();
/// Ask the server on `path` to restart as this binary, keeping every window
/// and program; returns once it answers as this version.
[[nodiscard]] Result<void> hand_over(const std::string& path);

// ── tty ───────────────────────────────────────────────────────────────────

[[nodiscard]] proto::Size tty_size(int fd) noexcept;

/// Latency probe: with ZERO_LAT_LOG=<dir> set, records `tag` and the
/// monotonic time in ns to <dir>/<pid>.lat (buffered; written at exit). Off:
/// one branch. For tools/latency.py: where a keystroke's time goes.
void lat(const char* tag) noexcept;

// (Raw mode, swallowing in-flight reports and the crash rescue are maya's:
// maya::SharedTty, <maya/runtime.hpp>.)

}  // namespace zero::sys
