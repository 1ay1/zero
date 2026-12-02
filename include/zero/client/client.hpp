#pragma once
// The zero client as a jaal program.
//
// The terminal's last row is zero's tab bar; the program gets the rows above
// it and writes them directly (see client/outer.hpp), so its output lands in
// the terminal's own scrollback and the mouse wheel and selection stay the
// terminal's. zero draws only the bar, and -- when you ask, with the prefix
// key or by clicking the bar's ⚡ -- an inline panel just above it, which
// takes the mouse while it's open.

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <jaal/jaal.hpp>

#include "zero/client/outer.hpp"
#include "zero/proto/protocol.hpp"
#include "zero/ui/inline.hpp"

namespace zero::client {

// ── host → program ────────────────────────────────────────────────────────
struct Stdin      { std::string bytes; std::int64_t now_ms = 0; };
struct FromServer { proto::ServerMsg msg; std::int64_t now_ms = 0; };
struct Winch      { proto::Size size; };
struct ServerLost { std::string why; };
struct EscTimeout {};
struct Tick       { std::int64_t now_ms = 0; };

// ── program → host ────────────────────────────────────────────────────────
struct WriteTty { std::string bytes; };
struct Send     { proto::ClientMsg msg; };
struct Farewell { std::string text; std::string restore = {}; };  // restore: bytes that give the tty back

using write_tty = jaal::pure_fx<WriteTty, "write_tty">;
using to_server = jaal::pure_fx<Send, "to_server">;
using farewell  = jaal::pure_fx<Farewell, "farewell">;

struct Client {
    struct Model {
        Outer outer;
        proto::Sessions sessions;
        std::string session;          // attached session's name
        char prefix = 'b';
        bool armed = false;           // the prefix was pressed
        bool in_paste = false;        // inside a bracketed paste: no prefix detection
        std::string key_rest;         // a half-received key / mouse sequence (panel open)
        std::int64_t now_ms = 0;
        std::string notify_style;     // OSC flavour for desktop notifications
        std::map<std::string, std::int64_t> seen;  // session -> active_ms when last viewed

        // the panel
        bool open = false;
        ui::PanelMode mode = ui::PanelMode::list;
        int selected = 0, scroll = 0, target = -1;
        std::string input;
        ui::Target hover;
        int panel_top = 0, panel_h = 0;  // rows the panel covers

        // what's on screen, for hit testing
        ui::Canvas bar_cv, panel_cv;
        std::string toast;
        // output that arrived while the panel covered the program's rows
        std::string held_output;
    };

    using Msg = std::variant<Stdin, FromServer, Winch, ServerLost, EscTimeout, Tick>;
    // jaal wants the effect row sorted by name.
    using Cmd = jaal::Cmd<Msg, farewell, to_server, write_tty>;

    static Cmd update(Model&, Stdin);
    static Cmd update(Model&, FromServer);
    static Cmd update(Model&, Winch);
    static Cmd update(Model&, ServerLost);
    static Cmd update(Model&, EscTimeout);
    static Cmd update(Model&, Tick);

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
