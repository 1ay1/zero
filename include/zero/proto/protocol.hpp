#pragma once
// The zero protocol: every message either side can send, as plain types.
//
// The encoding is derived from these declarations (proto/wire.hpp), and so is
// the handshake fingerprint: change a field here and old/new binaries refuse
// each other at connect time with a clear message instead of misparsing.

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "zero/proto/wire.hpp"

namespace zero::proto {

struct Size {
    std::uint16_t cols = 80;
    std::uint16_t rows = 24;
    constexpr bool operator==(const Size&) const = default;
};

// ── client → server ───────────────────────────────────────────────────────

enum class HelloMode : std::uint8_t { attach, query };

struct Hello {
    HelloMode mode = HelloMode::attach;
    Size size{};
    std::string session;        // empty: most recently used, or a new one
    bool create = true;         // create `session` if it doesn't exist
    std::string cwd;            // for a created session
    std::string term;           // the client's $TERM, exported into new sessions
    std::string colorterm;      // the client's $COLORTERM
    std::uint32_t history = 0;  // scrollback rows to replay on attach; 0 = all
    std::vector<std::string> command;  // for a created session; empty = login shell
};
struct Input   { std::string bytes; };
struct Resize  { Size size{}; };
struct Switch  { std::string name; };
struct Create  { std::string name; std::string cwd; std::vector<std::string> command; };  // empty name: auto
struct Rename  { std::string from; std::string to; };   // empty from: current session
struct Kill    { std::string name; };                   // empty: current session
struct Cycle   { std::int8_t dir = 1; };                // +1 next, -1 previous, 0 last-used
struct Detach  {};
struct List    {};
struct Redraw  {};                                      // repaint my screen in place
struct Shutdown {};

using ClientMsg = std::variant<Hello, Input, Resize, Switch, Create, Rename, Kill, Cycle, Detach,
                               List, Redraw, Shutdown>;

// ── server → client ───────────────────────────────────────────────────────

struct SessionInfo {
    std::uint32_t id = 0;
    std::string name;
    std::string title;           // OSC 0/2 from the program
    std::string cwd;             // OSC 7, when the shell reports it
    Size size{};
    std::uint32_t clients = 0;   // attached clients
    std::int64_t created_ms = 0;
    std::int64_t active_ms = 0;  // last output
    bool bell = false;           // rang while nobody was looking
    bool alt_screen = false;     // a full-screen program is running
    bool running = false;        // a command is running (OSC 133)
    std::string program;         // the pty's foreground process ("vim", "cargo")
    std::vector<std::string> preview;  // last screen lines, plain text
};

struct Attached {
    std::uint32_t id = 0;
    std::string name;
};
struct Output   { std::string bytes; };  // write these to the terminal, verbatim
struct Sessions { std::vector<SessionInfo> list; };
enum class Level : std::uint8_t { info, success, warning, error };
struct Notice   { Level level = Level::info; std::string session; std::string text; };
struct Bye      { std::string reason; bool session_ended = false; };

using ServerMsg = std::variant<Attached, Output, Sessions, Notice, Bye>;

// ── handshake ─────────────────────────────────────────────────────────────
// Before any frame, each side writes 16 raw bytes: the magic, then the
// fingerprint of both message sets. Raw bytes, so a changed Hello can't
// break the check that's meant to catch a changed Hello.

inline constexpr char kMagic[8] = {'z', 'e', 'r', 'o', 'p', 'r', '0', '\n'};
inline constexpr std::uint64_t kFingerprint =
    wire::fingerprint<ClientMsg>() * 31u ^ wire::fingerprint<ServerMsg>();

static_assert(wire::Wire<ClientMsg> && wire::Wire<ServerMsg>);

}  // namespace zero::proto
