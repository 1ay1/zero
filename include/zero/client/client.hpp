#pragma once
// The zero client as a jaal program.
//
// In LIVE mode it is a wire: keystrokes go to the server, output goes to the
// terminal verbatim. That's the whole trick to native scrollback. It only
// draws anything itself when you ask for an overlay (prefix + s, ?, ...), and
// it draws those on the terminal's alternate screen, so the primary screen
// and its scrollback come back untouched when the overlay closes.

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <jaal/jaal.hpp>

#include "zero/proto/protocol.hpp"

namespace zero::client {

// ── host → program ────────────────────────────────────────────────────────
struct Stdin      { std::string bytes; std::int64_t now_ms = 0; };
struct FromServer { proto::ServerMsg msg; std::int64_t now_ms = 0; };
struct Winch      { proto::Size size; };
struct ServerLost { std::string why; };
struct EscTimeout {};

// ── program → host ────────────────────────────────────────────────────────
struct WriteTty { std::string bytes; };
struct Send     { proto::ClientMsg msg; };
struct Farewell { std::string text; bool reset_terminal = true; };

using write_tty = jaal::pure_fx<WriteTty, "write_tty">;
using to_server = jaal::pure_fx<Send, "to_server">;
using farewell  = jaal::pure_fx<Farewell, "farewell">;

// ── overlay states: a closed sum, each with exactly the data it needs ─────
struct Live {};
// Asked the server for the session list; the overlay opens when it lands
// (we need to know whether the session is on the alternate screen first).
struct Waiting {
    enum class Next : std::uint8_t { switcher, help, rename, kill } next = Next::switcher;
};
struct Switcher {
    std::string query;
    int selected = 0;
    bool confirm_kill = false;
    std::string notice;
};
struct Help {};
struct Prompt {
    enum class Kind : std::uint8_t { rename, kill } kind = Kind::rename;
    std::string value;
};
using Overlay = std::variant<Live, Waiting, Switcher, Help, Prompt>;

struct Client {
    struct Model {
        Overlay overlay = Live{};
        char prefix = 'b';
        bool armed = false;            // the prefix was pressed; next key is a command
        bool in_paste = false;         // between ESC[200~ and ESC[201~: no prefix detection
        std::string key_rest;          // a half-received key sequence (overlay mode)
        std::string held;              // server output held back while an overlay is up
        bool held_overflow = false;
        bool overlay_on_alt = false;   // we switched to the alt screen to draw the overlay
        proto::Size size{};
        std::string session;           // attached session's name
        proto::Sessions sessions;
        std::int64_t now_ms = 0;
        std::string notify_style;      // "99" kitty, "777" foot, "9" others
    };

    using Msg = std::variant<Stdin, FromServer, Winch, ServerLost, EscTimeout>;
    // jaal wants the effect row sorted by name (one canonical type per set).
    using Cmd = jaal::Cmd<Msg, farewell, to_server, write_tty>;

    static Cmd update(Model&, Stdin);
    static Cmd update(Model&, FromServer);
    static Cmd update(Model&, Winch);
    static Cmd update(Model&, ServerLost);
    static Cmd update(Model&, EscTimeout);

    template <class E>
        requires std::constructible_from<Msg, E>
    static std::optional<Msg> on(const Model&, const E& e) { return Msg{e}; }
    static std::optional<Msg> on(const Model&, jaal::sig) { return std::nullopt; }
};

struct AttachOptions {
    std::string session;
    bool create = true;
    char prefix = 'b';
    std::uint32_t history = 0;
    std::vector<std::string> command;
};

/// Attach this terminal to a session (starting the server if needed).
int attach(const AttachOptions& opt);

}  // namespace zero::client
