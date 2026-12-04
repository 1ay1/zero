#pragma once
// Thin, typed wrappers over the POSIX calls zero needs. Everything that can
// fail returns std::expected with the errno text; nothing throws.

#include <expected>
#include <string>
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
/// Connect, starting a server daemon first if none is listening.
[[nodiscard]] Result<Fd> connect_or_spawn_server();

// ── tty ───────────────────────────────────────────────────────────────────

[[nodiscard]] proto::Size tty_size(int fd) noexcept;

/// After turning the terminal's reports off (mouse, focus): swallow what it
/// already sent -- reports in flight would otherwise be read by the next
/// program on this terminal (the shell) as typed junk like `[<35;12;5M`.
/// Waits until the input has been quiet for 40 ms (at most 300 ms), then
/// discards everything pending. `fd` must be in raw mode.
void drain_reports(int fd) noexcept;

/// Puts a tty in raw mode for its lifetime and restores it after.
class RawMode {
public:
    explicit RawMode(int fd);
    ~RawMode();
    RawMode(const RawMode&) = delete;
    RawMode& operator=(const RawMode&) = delete;
    [[nodiscard]] bool active() const noexcept { return ok_; }
    void restore() noexcept;

private:
    int fd_;
    bool ok_ = false;
    alignas(8) unsigned char saved_[64]{};  // struct termios
};

}  // namespace zero::sys
