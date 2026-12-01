#pragma once
// The zero server as a jaal program.
//
//   events in  ── Accepted / FromClient / ClientGone / PtyData / PtyClosed
//   effects out ─ ToClient / DropClient / ToPty / SizePty / Spawn / Hangup
//
// `Server` is PURE: it owns every session's terminal model and every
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
struct PtyData    { SessionId id; std::string bytes; std::int64_t now_ms = 0; };
struct PtyClosed  { SessionId id; };
struct Spawned    { SessionId id; pid_t pid = -1; };
struct SpawnFailed{ SessionId id; std::string why; };
struct Foreground { SessionId id; std::string program; std::string cwd; };  // the pty's foreground job changed
struct Tick       {};  // throttled repaint of mirror clients
struct Push       {};  // throttled session-list update to attached clients

// ── program → host ────────────────────────────────────────────────────────
struct ToClient   { ClientId id; SessionId session; std::string frames; };  // already framed
struct DropClient { ClientId id; };                                         // after a flush
struct ToPty      { SessionId id; std::string bytes; };
struct SizePty    { SessionId id; proto::Size size; };
struct Spawn      { SessionId id; sys::SpawnSpec spec; };
struct Hangup     { SessionId id; };

using to_client   = jaal::pure_fx<ToClient, "to_client">;
using drop_client = jaal::pure_fx<DropClient, "drop_client">;
using to_pty      = jaal::pure_fx<ToPty, "to_pty">;
using size_pty    = jaal::pure_fx<SizePty, "size_pty">;
using spawn       = jaal::pure_fx<Spawn, "spawn">;
using hangup      = jaal::pure_fx<Hangup, "hangup">;

struct Session {
    SessionId id;
    std::string name;
    std::shared_ptr<toe::term::Model> term;  // shared_ptr: Model copies stay cheap
    pid_t pid = -1;
    proto::Size size{};
    std::int64_t created_ms = 0;
    std::int64_t active_ms = 0;
    std::uint64_t used = 0;          // MRU clock
    bool bell = false;
    std::string program;             // foreground process name
    std::string cwd;                 // its working directory (from /proc; OSC 7 wins when present)
    std::uint64_t seen_command = 0;  // last OSC-133 command we reported
};

struct Client {
    ClientId id;
    bool hello = false;
    bool attach_mode = false;
    proto::Size size{};
    SessionId session{};
    SessionId previous{};
    bool synced = false;         // outer terminal mirrors the session: pass bytes through
    bool primary_valid = false;  // its primary screen holds the session's (not true if attached on alt)
    bool dirty = false;          // a mirror client owes a repaint
    std::uint32_t history = 0;
    std::string term, colorterm;
    std::shared_ptr<term::PassFilter> filter = std::make_shared<term::PassFilter>();
};

struct Server {
    struct Model {
        std::map<SessionId, Session> sessions;
        std::map<ClientId, Client> clients;
        std::uint32_t next_session = 1;
        std::uint64_t clock = 0;
        bool shutting_down = false;
        bool sessions_dirty = false;  // the session list changed: tell attached clients
    };

    using Msg = std::variant<Accepted, FromClient, ClientGone, PtyData, PtyClosed, Spawned, SpawnFailed,
                             Foreground, Tick, Push>;
    // jaal wants the effect row sorted by name (one canonical type per set).
    using Cmd = jaal::Cmd<Msg, drop_client, hangup, size_pty, spawn, to_client, to_pty>;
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

    static Sub subscribe(const Model&);
    static auto subs_key(const Model& m) {
        bool any = false;
        for (const auto& [_, c] : m.clients) any = any || c.dirty;
        return std::pair{any, m.sessions_dirty};
    }

    // Host events become messages one-to-one; signals are left to jaal's
    // default (terminate/interrupt/hangup end the run, release() hangs up).
    template <class E>
        requires std::constructible_from<Msg, E>
    static std::optional<Msg> on(const Model&, const E& e) { return Msg{e}; }
    static std::optional<Msg> on(const Model&, jaal::sig) { return std::nullopt; }
};

/// Run the server on the default socket until the last session ends.
int run_server(bool foreground);

}  // namespace zero::server
