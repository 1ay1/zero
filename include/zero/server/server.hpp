#pragma once
// The zero server as a jaal program.
//
//   events in  ── Accepted / FromClient / ClientGone / PtyData / PtyClosed
//   effects out ─ ToClient / DropClient / ToPty / SizePty / Spawn / Hangup
//
// The model is a browser's: a WINDOW is what you attach a terminal to; it
// holds TABS, each a shell (pty + terminal model). Detach and the window
// keeps running with all its tabs; `zero` brings it back.
//
// `Server` is PURE: it owns every tab's terminal model and every
// client's state, and never touches a file descriptor. `Host` (host.cpp) owns
// the sockets and ptys and turns readiness into events. The same Server runs
// under jaal's headless host in tests, with no fds at all.

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <jaal/jaal.hpp>

#include "zero/core/id.hpp"
#include "zero/proto/protocol.hpp"
#include "zero/sys/sys.hpp"
#include "zero/term/snapshot.hpp"

namespace toe::term {
struct Model;
}

namespace zero::server {

// ── host → program ────────────────────────────────────────────────────────
struct Accepted   { ClientId id; std::int64_t now_ms = 0; };
struct FromClient { ClientId id; proto::ClientMsg msg; std::int64_t now_ms = 0; };
struct ClientGone { ClientId id; };
struct PtyData    { TabId id; std::string bytes; std::int64_t now_ms = 0; };
struct PtyClosed  { TabId id; };
struct Spawned    { TabId id; pid_t pid = -1; };
struct SpawnFailed{ TabId id; std::string why; };
struct Foreground { TabId id; std::string program; std::string cwd; };  // the pty's foreground job changed
struct Tick       {};  // throttled repaint of mirror clients
struct Push       {};  // throttled window/tab list update to attached clients
struct SaveTick   {};  // a second went by: save the state if it changed

// ── program → host ────────────────────────────────────────────────────────
struct ToClient   { ClientId id; TabId tab; std::string frames; };  // already framed
struct DropClient { ClientId id; };                                         // after a flush
struct ToPty      { TabId id; std::string bytes; };
struct SizePty    { TabId id; proto::Size size; };
struct Spawn      { TabId id; sys::SpawnSpec spec; };
struct Hangup     { TabId id; };
struct Persist    { std::string bytes; };  // write the saved state (atomically)

using to_client   = jaal::pure_fx<ToClient, "to_client">;
using drop_client = jaal::pure_fx<DropClient, "drop_client">;
using to_pty      = jaal::pure_fx<ToPty, "to_pty">;
using size_pty    = jaal::pure_fx<SizePty, "size_pty">;
using spawn       = jaal::pure_fx<Spawn, "spawn">;
using hangup      = jaal::pure_fx<Hangup, "hangup">;
using persist     = jaal::pure_fx<Persist, "persist">;

struct Tab {
    TabId id;
    WindowId window;
    std::string name;                // set by the user; empty: automatic label
    std::shared_ptr<toe::term::Model> term;  // shared_ptr: Model copies stay cheap
    pid_t pid = -1;
    proto::Size size{};
    std::int64_t created_ms = 0;
    std::int64_t active_ms = 0;
    std::uint64_t used = 0;          // MRU clock (within its window)
    bool bell = false;
    std::uint8_t done = 0;           // a command finished unwatched: 1 ok, 2 failed (until looked at)
    bool nested = false;             // a zero runs in it (it said so: OSC 7777;zero;on)
    std::string program;             // foreground process name
    std::string cwd;                 // its working directory (from /proc; OSC 7 wins when present)
    std::uint64_t seen_command = 0;  // last OSC-133 command we reported
    std::vector<std::string> command;  // what it was started with (to start it again after a restart)
    std::string term_name, colorterm;  // $TERM / $COLORTERM it was started with
};

struct Window {
    WindowId id;
    std::string name;
    std::vector<TabId> tabs;         // in tab order
    TabId active{};                  // the tab it shows
    TabId previous{};                // for "last tab"
    std::int64_t created_ms = 0;
    std::uint64_t used = 0;          // MRU clock
};

struct Client {
    ClientId id;
    bool hello = false;
    bool attach_mode = false;
    proto::Size size{};
    WindowId window{};
    TabId tab{};                 // the window's tab this terminal currently shows
    bool synced = false;         // outer terminal mirrors the tab: pass bytes through
    bool primary_valid = false;  // its primary screen holds the tab's (not true if attached on alt)
    bool dirty = false;          // a mirror client owes a repaint
    bool watching = false;       // its panel is open: listings carry live screen previews
    std::uint32_t history = 0;
    std::string term, colorterm;
    std::shared_ptr<term::PassFilter> filter = std::make_shared<term::PassFilter>();
};

struct Server {
    struct Model {
        std::map<TabId, Tab> tabs;
        std::map<WindowId, Window> windows;
        std::map<ClientId, Client> clients;
        std::uint32_t next_tab = 1, next_window = 1;
        std::uint64_t clock = 0;
        bool shutting_down = false;
        bool dirty = false;  // the window/tab list changed: tell attached clients
        // saving: the layout soon after it changes, screens now and then
        bool layout_dirty = false, screen_dirty = false;
        std::uint32_t save_ticks = 0;
    };

    using Msg = std::variant<Accepted, FromClient, ClientGone, PtyData, PtyClosed, Spawned, SpawnFailed,
                             Foreground, Tick, Push, SaveTick>;
    // jaal wants the effect row sorted by name (one canonical type per set).
    using Cmd = jaal::Cmd<Msg, drop_client, hangup, persist, size_pty, spawn, to_client, to_pty>;
    using Sub = jaal::Sub<Msg>;

    static Cmd update(Model&, Accepted);
    static Cmd update(Model&, FromClient);
    static Cmd update(Model&, ClientGone);
    static Cmd update(Model&, PtyData);
    static Cmd update(Model&, PtyClosed);
    static Cmd update(Model&, Spawned);
    static Cmd update(Model&, SpawnFailed);
    static Cmd update(Model&, Foreground);
    static Cmd update(Model&, Tick);
    static Cmd update(Model&, Push);
    static Cmd update(Model&, SaveTick);

    /// The saved state of `m` (its windows, tabs, folders and recent output).
    [[nodiscard]] static std::string save(const Model& m, std::int64_t now_ms);
    /// A model rebuilt from saved state, and the shells to start for it.
    [[nodiscard]] static std::pair<Model, Cmd> restore(std::string_view saved, std::int64_t now_ms);

    static Sub subscribe(const Model&);
    static auto subs_key(const Model& m) {
        bool any = false;
        for (const auto& [_, c] : m.clients) any = any || c.dirty;
        return std::tuple{any, m.dirty, m.layout_dirty || m.screen_dirty};
    }

    // Host events become messages one-to-one; signals are left to jaal's
    // default (terminate/interrupt/hangup end the run, release() hangs up).
    template <class E>
        requires std::constructible_from<Msg, E>
    static std::optional<Msg> on(const Model&, const E& e) { return Msg{e}; }
    static std::optional<Msg> on(const Model&, jaal::sig) { return std::nullopt; }
};

/// Run the server on the default socket until the last tab closes.
int run_server(bool foreground);

}  // namespace zero::server
