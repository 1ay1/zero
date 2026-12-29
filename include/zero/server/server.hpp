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
#include <deque>
#include <map>
#include <set>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <maya/runtime.hpp>  // the runtime, through maya: zero -> maya -> jaal
#include <toe/term/pack.hpp>    // (...as toe's own cells, or as terminal bytes)
#include <toe/term/update.hpp>  // (Tab::term(): a saved screen put back on first use)

#include "zero/core/id.hpp"
#include "zero/proto/protocol.hpp"
#include "zero/server/handoff.hpp"
#include "zero/sys/sys.hpp"
#include "zero/term/pictures.hpp"
#include "zero/term/snapshot.hpp"

namespace toe::term {
struct Model;
}

namespace zero::server {

// ── host → program ────────────────────────────────────────────────────────
struct Accepted   { ClientId id; std::int64_t now_ms = 0; };
struct FromClient { ClientId id; proto::ClientMsg msg; std::int64_t now_ms = 0; };
struct ClientGone { ClientId id; };
/// It hasn't read what it was sent when more comes (behind), or has again. Stuck: owed a lot for a while, and hardly taking any.
struct ClientLag  { ClientId id; bool behind = false; bool stuck = false; };
struct HandoffAsked { std::string exe; };  // a client asks: hand everything over to that zero binary
struct HandoffFailed {};  // the exec didn't happen: carry on as we were
struct PtyData    { TabId id; std::string bytes; std::int64_t now_ms = 0; };
struct PtyClosed  { TabId id; };
struct Spawned    { TabId id; sys::Pid pid = -1; };
struct SpawnFailed{ TabId id; std::string why; };
struct Foreground { TabId id; std::string program; std::string cwd; };  // the pty's foreground job changed
struct Tick       {};  // throttled repaint of mirror clients
struct Push       {};  // throttled window/tab list update to attached clients
struct SaveTick   {};  // a second went by: save the state if it changed
struct FgTick     {};  // look at what each tab runs (a quiet command prints nothing to notice it by)
struct SaveSlice  {};  // tabs' saved output is behind: paint a few (≤ 1 ms), then let the loop breathe
struct FeedSlice  {};  // after a restart: put a few tabs' saved screens back (≤ 2 ms), the server answering in between
struct SpawnSlice {};  // after a crash or a reboot: start a couple more of the waiting shells
struct SaveDone   {};  // the background writer finished a save

// ── program → host ────────────────────────────────────────────────────────
// already framed; `from`: the pty whose output this is (a pane of the tab),
// paused if the client lags too far behind; `onlooker`: it only looks on (a
// mirror) -- nothing is ever paused for it. Empty frames ask whether a client
// that was behind still is (ClientLag).
struct ToClient   { ClientId id; TabId tab; std::string frames; TabId from{}; bool onlooker = false; };
struct DropClient { ClientId id; };                                         // after a flush
struct ToPty      { TabId id; std::string bytes; };
struct SizePty    { TabId id; proto::Size size; std::uint16_t cell_w = 0, cell_h = 0; };  // (cell: px, when the terminal said)
struct Spawn      { TabId id; sys::SpawnSpec spec; };
struct Hangup     { TabId id; };
struct Adopt      { TabId id; int fd = -1; sys::Pid pid = -1; std::string pending; };  // pending: keys the shell hadn't taken yet
/// Hand client `client` tab `tab`'s terminal with `frame` (DirectInput) -- if
/// nothing is still queued for that shell or that client (or it'd reorder):
/// otherwise nothing, and it goes on through the server.
struct GiveInput  { ClientId client; TabId tab; std::string frame; };
struct Handoff    { std::string exe; handoff::State state; };  // exec `exe` with these windows (the host adds each tab's terminal)  // a shell handed over (zero/server/handoff.hpp): watch its terminal
struct Persist    { std::string bytes; bool closing = false; bool write = true; };  // write the saved state (atomically); closing: it's the last -- stop listening right after; write: false, just stop listening (a save is still being written: the lock stays this server's until it ends)
// stop reading the shells' output (a restart is under way), or go on: `tabs`'
// shells (a window whose terminal is coming back), or every one when empty
struct HoldPtys   { bool on = true; std::vector<TabId> tabs = {}; };
struct WriteFile  { std::string path, bytes; };  // a small private file (the session's: sys::session_file)
struct SampleFg   {};  // the host: each terminal's foreground job, emitting Foreground where it changed

using adopt_pty   = maya::pure_fx<Adopt, "adopt_pty">;
using give_input  = maya::pure_fx<GiveInput, "give_input">;
using hand_off    = maya::pure_fx<Handoff, "hand_off">;
using to_client   = maya::pure_fx<ToClient, "to_client">;
using drop_client = maya::pure_fx<DropClient, "drop_client">;
using to_pty      = maya::pure_fx<ToPty, "to_pty">;
using size_pty    = maya::pure_fx<SizePty, "size_pty">;
using spawn       = maya::pure_fx<Spawn, "spawn">;
using hangup      = maya::pure_fx<Hangup, "hangup">;
using persist     = maya::pure_fx<Persist, "persist">;
using hold_ptys   = maya::pure_fx<HoldPtys, "hold_ptys">;
using sample_fg   = maya::pure_fx<SampleFg, "sample_fg">;
using write_file  = maya::pure_fx<WriteFile, "write_file">;

/// Windows hold tabs; a tab holds frames; a frame shows a buffer.
///
/// A BUFFER is a running thing with a screen: a shell or a program on its
/// terminal, its history, its marks. Each lives in one tab (its home) and
/// runs until its program exits or its home closes -- whether or not any
/// frame shows it. (In the code a buffer is a `Tab` object: a listed tab
/// is a buffer that's also a home; a split's other buffers are owned by it,
/// `split_of`.)
///
/// A FRAME is a place in a tab that shows one buffer: a leaf of the tab's
/// layout. A tab of one frame shows its own buffer (no layout), or -- a
/// layout of one leaf -- another. Any frame may show any buffer: its tab's
/// own, one of its tab's that's put away, or another tab's (any window's),
/// shown live in both places at once -- even in several frames of one tab
/// (the focused one sizes it; the others show it cropped). Each frame has
/// its own id (`frame`, unique in its tab while the tab lives). The layout
/// is a tree of splits, stored flat, root at 0.
struct FrameNode {
    TabId buffer{};      // a leaf (a frame): the buffer it shows
    bool across = false; // a split: side by side (else one above the other)
    int pct = 50;        // the first child's share
    int a = -1, b = -1;  // children
    std::uint32_t frame = 0;  // a leaf: its id in the tab (runtime only: never saved)
};

struct Tab {
    TabId id;
    TabId split_of{};                // a buffer owned by that tab (not listed in the window); shown in its frames or put away
    std::vector<FrameNode> layout;   // its frames (empty: one frame, showing its own buffer)
    std::uint32_t focus_frame = 0;   // the frame keys go to (its FrameNode::frame)
    std::uint32_t next_frame = 1;    // the next frame id
    bool zoom = false;               // the focused frame fills the tab
    proto::Size area{};              // its frames' space (when it has a layout)
    std::vector<TabId> owned;        // a home tab: the buffers it owns besides its own (split_of == this)
    WindowId window;
    std::string name;                // set by the user; empty: automatic label
    // The tab's terminal: screen, history, modes. Only through term(): after
    // a restart a tab's saved screen waits in `unfed` and is put back the
    // first time anything looks at it (a terminal showing it, its shell's
    // output, a save) -- or, in the background, a moment after the server
    // starts. So the server answers at once, however much history there is,
    // and nothing can ever see a tab without its past.
    struct Unfed {
        maya::shared<std::string> screen = maya::shared<std::string>::make();  // its saved output: a toe pack (toe::term::is_packed) or terminal bytes (shared: the save holds the same bytes)
        std::string after;   // said under it (terminal bytes): "zero restarted · a new shell"
        bool fresh = false;  // a new shell under it (a crash, a reboot): what ran before keeps its output, not its modes
        std::optional<std::deque<toe::term::CommandBlock>> blocks;  // its commands (a hand-off carries them)
        toe::term::ShellZone zone{};
        std::optional<std::string> working_dir;
    };
    mutable std::optional<Unfed> unfed;
    const std::shared_ptr<toe::term::Model>& term() const {
        if (unfed) [[unlikely]] {
            Unfed u = std::move(*unfed);
            unfed.reset();
            const std::string& saved = *u.screen;
            if (toe::term::is_packed(saved)) {
                // toe's own cells, straight back (no parsing); a fresh shell
                // starts on the line under what was there
                (void)toe::term::unpack(*term_, saved, !u.fresh);
                if (u.fresh) term::below_output(*term_);
            } else {
                (void)toe::term::feed_output(*term_, saved);
            }
            if (!u.after.empty()) (void)toe::term::feed_output(*term_, u.after);
            if (u.blocks) term_->commands.restore(std::move(*u.blocks), u.zone);
            if (u.working_dir) term_->working_dir = std::move(*u.working_dir);
        }
        return term_;
    }
    // For listings only (a title, a running command, alt screen): the
    // terminal as it is, its past maybe not back yet -- a moment after a
    // restart -- and the listing goes out again once it is (FeedSlice).
    const toe::term::Model& peek() const { return *term_; }
    const std::string& working_dir() const { return unfed && unfed->working_dir ? *unfed->working_dir : term_->working_dir; }
    std::shared_ptr<toe::term::Model> term_;  // (term(), never this: it may not have its past yet)
    sys::Pid pid = -1;
    proto::Size size{};
    std::int64_t created_ms = 0;
    std::int64_t active_ms = 0;
    std::uint32_t wipes = 0;     // times its program cleared its history (ED 3), the last at...
    std::int64_t wiped_ms = 0;
    bool wiped_in_sync = false;  // ...within a synchronized update
    std::int64_t resized_ms = 0;  // when going from one terminal to another last gave it another size
    std::int64_t reprint_ms = 0;  // its program clears and prints its history anew at a new size: how long after (0: it doesn't)
    ClientId live_by{};          // Live view: the terminal that scrolled it last, which the others follow (none: it is live)
    std::int64_t unseen_ms = 0;  // last output while no terminal showed it
    std::int64_t left_ms = 0;    // when a terminal last switched away from it
    std::uint64_t used = 0;          // MRU clock (within its window)
    // The last use of it (Client::input_ms), and two terminals of two sizes
    // both typing in it: how often its size changed hands just now, since when.
    std::int64_t input_ms = 0, turn_ms = 0;
    int turns = 0;
    bool bell = false;
    std::uint8_t done = 0;           // a command finished unwatched: 1 ok, 2 failed (until looked at)
    bool nested = false;             // a zero runs in it (it said so: OSC 7777;zero;on)
    TabId nested_by{};               // ...the shell whose output said so (a frame's, in a split tab)
    std::int64_t nested_ms = 0;      // ...and when: its own shell back in front after that means it's gone
    std::string zero_cut;            // the start of such a word, when a read ended inside it
    std::string program;             // foreground process name
    std::string cwd;                 // its working directory (from /proc; OSC 7 wins when present)
    std::uint64_t seen_command = 0;  // last OSC-133 command we reported
    std::string retype;              // after a restart: what ran here, typed at the new shell's first prompt (not run)
    // Saving costs what changed, not what exists: the tab's saved output,
    // painted when it last changed (out_gen counts its output and resizes),
    // immutable and shared (maya::shared) -- a save hands it to the writer
    // in the background without copying a byte.
    mutable std::uint64_t out_gen = 1, saved_gen = 0;
    mutable std::optional<maya::shared<std::string>> saved_screen;  // terminal bytes: what any zero reads (the screen, for an older one)
    mutable std::optional<maya::shared<std::string>> saved_pack;    // a toe pack: its history and screen, read back without parsing
    // Its history, packed row by row as it scrolls in (each row once): a save
    // writes its newest rows from it, a hand-off all of them (mutable: a
    // cache -- the hand-off tops it up with what came since).
    mutable term::TranscriptCache transcript;
    bool save_queued = false;        // in Model::stale (its saved output is older than it)
    // The menu's live preview of it, painted when it last changed (shot_gen).
    mutable std::uint64_t shot_gen = 0;
    mutable proto::ScreenShot shot;
    bool queued = false;             // in Model::changed (its activity goes out with the next Push)
    std::size_t history_cap = 0;     // the history it keeps now (lines)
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
    std::vector<std::string> places; // terminals that last showed it (Hello::place), oldest first: `zero` there brings it back
    std::int64_t left_ms = 0;        // when its last terminal left (wall clock; 0: never, or before a restart)
    // The last use of it (Client::input_ms): its tabs keep that terminal's
    // size. Another terminal still showing it after that one left or moved
    // on mirrors them until it's used itself -- the size is never handed on.
    std::int64_t input_ms = 0;
    // Taken over in a restart: terminals that showed it, still coming back.
    // Its shells' output waits for them -- only its, never another window's.
    int awaited = 0;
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
    bool behind = false;         // it hasn't read what it was sent (ClientLag): a mirror's next picture waits until it has
    bool stuck = false;          // ...and hardly reads at all: only looking on, it's let go of (paint_mirrors)
    bool rejoin = false;         // a mirror of the tab's own size: in step again once the tab is quiet
    bool wants_size = false;     // used, but another terminal is typing in the tab: it takes the size when that one pauses
    // What it shows as a mirror: the next picture is only the rows that changed.
    struct Mirror {
        TabId of{};                                // the tab `rows` are of
        std::vector<std::uint64_t> rows;           // toe's token of each of its rows, as last sent
        std::vector<toe::term::Cell> cells;        // ...and what is in them
        std::shared_ptr<toe::term::Model> canvas;  // a split tab: composed here at its own size, shown from here
        std::int64_t at_ms = 0;                    // when it was last sent one
        term::View view = {};                      // the part of the tab it shows
        bool placed = false;                       // ...chosen (else the cursor's, at once)
        std::int64_t away_ms = 0;                  // since when the cursor is outside it (0: it isn't)
        std::int64_t held_ms = 0;                  // since when a program's half-drawn frame keeps it waiting
    } mirror;
    // Scrolled back (proto::Scroll): the row its view starts at, marked in the
    // buffer's terminal as `shown`'s are, so it is the same text at any width
    // and after any output. `up` rows above history_base when `told` was the
    // count its place was said against (HistoryView::pushed).
    struct Reading {
        bool marked = false;
        int off = 0, cols = 0;
        std::int64_t up = 0;
        std::uint64_t told = 0, pushed = 0;
        // The program cleared its history since (Tab::wipes) and prints it anew:
        // the mark is worth nothing, the text it was on is looked for.
        std::uint32_t wipes = 0;
        std::int64_t base = 0;     // history_base when it was placed
        std::int64_t looked_ms = 0;  // looked for in vain, in what was there at this time (Tab::active_ms)
        term::SaidText said = {};  // the view's rows, as it was last scrolled
    };
    std::map<std::uint32_t, Reading> readings;  // by buffer: each keeps its place while another is read
    std::map<std::uint32_t, proto::Scroll> scroll_waits;  // views asked for while the text they are on is being printed anew: answered when it's there (by Scroll::of)
    bool watching = false;       // its panel is open: listings carry live screen previews...
    std::uint32_t watch_window = 0;  // ...of this window's tabs (0: its own)
    struct FrameShown {
        std::vector<std::uint64_t> rows;     // as Mirror's
        std::vector<toe::term::Cell> cells;
        std::string title;                   // as last sent (repainted only when it changes)
        int title_w = 0;                     // the cells it takes
    };
    std::map<std::uint32_t, FrameShown> frame_rows;  // split tab: each frame's rows already on its terminal (by frame id)
    std::string frame_modes, frame_cursor;           // ...the modes and the cursor it was last given
    bool numbers_on = false;     // ⌃A w: one-key labels show over the frames' output
    int drag_node = -1;          // dragging a pane border (a layout node)
    std::int64_t press_ms = 0;   // the last press on a split tab: when and where (double clicks)
    int press_x = -1, press_y = -1;
    std::uint32_t history = 0;
    TabId fresh_tab{};           // a tab started at this terminal's cursor: it already shows it
    bool mode_fullscreen = false;  // its Mode setting; with the tab's shape: proto::shows_fullscreen
    bool live_view = false;        // its Live view setting (proto::Follow)
    bool live_ask = false;         // ...it shows another tab now: to be told where that one is read
    proto::Look look{};          // its zero theme's colours (0: none told: the terminal's own)
    proto::Colors colors{};      // its terminal's own colours (OSC 10/11/4): what its tabs answer a program that asks
    bool told_split = false;     // the shape this terminal was last told its tab has (Attached / TabShape)
    TabId told_buffer{};         // ...and the buffer its one frame shows (a change is told too: DirectInput ends)
    // Fullscreen for a while (a split, the Mode setting): the tab it left
    // inline (what its scrollback has of it: `shown`).
    TabId left_inline{};
    // What its own scrollback has of a buffer it showed inline, in step: every
    // row above the one its screen began at when it last did. That row is
    // marked in the buffer's terminal under this terminal's id (toe's marks:
    // one follows its row through rewraps, rows falling out of a full
    // history, a cleared one) -- the row that starts its line, `off` rows of
    // the line's wrap above it at `cols` wide. Unmarked (a full-screen program
    // was up): by `pushed`, its pushed_rows then.
    struct Shown {
        std::uint64_t pushed = 0;
        bool marked = false;
        int off = 0, cols = 0;
    };
    std::map<std::uint32_t, Shown> shown;  // by buffer
    std::string why;             // why it shows another tab now: said on the divider in its scrollback ("from 2 logs")
    TabId inline_buffer{};       // the buffer its inline screen shows (a one-frame tab's: its own or another's)
    std::string place;           // which terminal this is (Hello::place)
    bool restart_ready = false;  // the server is restarting: this terminal sent all it had (RestartReady)
    bool resume_exact = false;   // came back after a restart: its terminal shows the tab already, byte for byte
    bool resume_in_use = true;   // ...and it was the terminal in use then (else it mirrors, as it did)
    int keep_rows = 0;           // ...the top rows that are the terminal's own (never painted)
    int lead_scroll = 0;         // inline, after a resize: rows its terminal must push up before the repaint
    std::int64_t input_ms = 0;   // when it was last used (typed, focused, attached): the busiest takes the size
    bool own = false;            // a bare `zero` here brought back this terminal's own window (Attached says so once)
    // Following another terminal's tab switches: they settle a moment before
    // this one shows them, so a burst of them writes one divider, not many.
    TabId follow{};
    int follow_n = 0;
    std::int64_t follow_at = 0;
    proto::Sizing told_sizing{}; // what it was last told about the tab's size
    std::string term, colorterm;
    std::shared_ptr<const std::vector<std::string>> env;  // its environment (Hello::env): its new tabs start with it
    std::shared_ptr<term::PassFilter> filter = std::make_shared<term::PassFilter>();
    term::Pictures pics;         // what pictures its terminal shows in a split tab's frames (Pixels says it can)
};

struct Server {
    struct Model {
        std::map<TabId, Tab> tabs;
        std::map<WindowId, Window> windows;
        std::map<ClientId, Client> clients;
        std::uint32_t next_tab = 1, next_window = 1;
        std::uint64_t clock = 0;
        bool mirrors_made = false;    // a resize just left terminals of another size mirroring: painted with the message that did it
        int umask = -1;               // the file mode mask of the terminal that said hello last: a new shell's (-1: the one the server was started from)
        // The environment of the terminal attached last: a new shell's, when
        // no terminal asked for it (a restore). And what running shells were
        // told of where you sit (sys::session_script): from which terminal,
        // the names, the text.
        std::shared_ptr<const std::vector<std::string>> env;
        std::string session_path;  // "": don't tell
        ClientId session_from{};
        std::set<std::string> session_names;
        std::string session_told;
        // Clipboard questions out to a terminal: who asked, and how the
        // answer goes back (ClipReply).
        struct ClipAsked {
            TabId tab{};
            ClientId client{};
            bool kitty = false, read = true, bel = false;
            std::string id, targets;
        };
        std::map<std::uint32_t, ClipAsked> clip_asked;
        std::uint32_t next_clip = 1;
        bool cell_known = false;      // a terminal said its cell (Pixels): the shells' terminals get pixel sizes
        int cell_w = 8, cell_h = 16;  // a terminal's cell in px, as last told (Pixels): what an image's size in cells comes from
        bool shutting_down = false;
        bool dirty = false;  // the window/tab list changed: tell attached clients (the whole list)
        std::vector<TabId> changed;  // only these tabs' activity changed: just them (TabsChanged)
        // saving: the layout soon after it changes, screens now and then
        bool layout_dirty = false, screen_dirty = false;
        std::uint32_t save_ticks = 0;
        // Restarting as another zero (an upgrade): every terminal told, the
        // shells' output held; the hand-off goes once each terminal said it
        // sent all it had (RestartReady), or at `restart_deadline`.
        std::string restarting;
        std::int64_t restart_deadline = 0;
        bool handed = false;  // the hand-off is out: the exec is the host's now
        // Taken over: the terminals that were attached come back in place;
        // the shells' output waits for them (none scrolls past one), until
        // `resume_deadline`.
        int resuming = 0;
        std::int64_t resume_deadline = 0;
        // Every tab's history shares one budget (lines): many busy tabs never
        // push the machine into swap. Each tab's cap follows the count, a few
        // tabs a tick (a re-cap copies the tab's history: never all at once).
        std::size_t history_cap = 0;
        std::size_t history_for = 0;  // the tab count it was set for (another count: set again)
        int recap_pending = 0;  // how many tabs wait for theirs
        std::deque<TabId> stale;  // tabs whose saved output is older than they are: painted a slice at a time, oldest first
        std::deque<TabId> unfed;  // after a restart: tabs whose saved screen isn't back yet (Tab::unfed), put back a slice at a time
        bool unfed_sorted = false;  // ...the most recently used windows first (sorted once, on the first slice)
        // After a crash or a reboot: the shells of windows nobody's back in
        // yet, started a couple at a time (SpawnSlice), the most recent
        // window first -- or the moment a terminal shows one (show()). The
        // window used last starts at once; a terminal isn't kept waiting
        // for thirty shells to fork.
        std::deque<std::pair<TabId, sys::SpawnSpec>> spawn_later;
        bool defer_spawns = false;  // (from_saved, restoring: create_tab queues here instead)
        // Saving is the background's (a jaal task): the loop hands it the
        // layout and each tab's saved output (shared, not copied); one
        // write at a time, the newest state last.
        std::string state_path;  // where (empty: don't save)
        bool saving = false;     // a write is under way
        bool save_again = false; // ...and the state changed since it began
        bool quit_after = false; // the server ends once the last save is down
    };

    using Msg = std::variant<Accepted, FromClient, ClientGone, ClientLag, PtyData, PtyClosed, Spawned, SpawnFailed,
                             Foreground, Tick, Push, SaveTick, FgTick, HandoffAsked, HandoffFailed, SaveSlice, SaveDone, FeedSlice, SpawnSlice>;
    // jaal wants the effect row sorted by name (one canonical type per set).
    using Cmd = maya::Cmd<Msg, adopt_pty, drop_client, give_input, hand_off, hangup, hold_ptys, persist, sample_fg, size_pty, spawn, to_client, to_pty, write_file>;
    using Sub = maya::Sub<Msg>;

    static Cmd update(Model&, Accepted);
    static Cmd update(Model&, FromClient);
    static Cmd update(Model&, ClientGone);
    static Cmd update(Model&, ClientLag);
    static Cmd update(Model&, PtyData);
    static Cmd update(Model&, PtyClosed);
    static Cmd update(Model&, Spawned);
    static Cmd update(Model&, SpawnFailed);
    static Cmd update(Model&, Foreground);
    static Cmd update(Model&, Tick);
    static Cmd update(Model&, Push);
    static Cmd update(Model&, SaveTick);
    static Cmd update(Model&, FgTick);
    static Cmd update(Model&, HandoffAsked);
    static Cmd update(Model&, HandoffFailed);
    static Cmd update(Model&, SaveSlice);
    static Cmd update(Model&, FeedSlice);
    static Cmd update(Model&, SpawnSlice);
    static Cmd update(Model&, SaveDone);

    /// The saved state of `m` (its windows, tabs, folders and recent output).
    [[nodiscard]] static std::string save(const Model& m, std::int64_t now_ms);
    /// A model rebuilt from saved state, and the shells to start for it.
    /// `unread`: the bytes held something and it couldn't be read (damaged,
    /// or another zero's format) -- the caller keeps the file aside.
    [[nodiscard]] static std::pair<Model, Cmd> restore(std::string_view saved, std::int64_t now_ms, bool* unread = nullptr);

    /// A shell handed over: its terminal's master side, its pid.
    struct Adopted { int fd = -1; sys::Pid pid = -1; std::string pending = {}; };
    /// The model as a hand-off, each tab painted whole (its terminal's fd is
    /// the host's to fill in: handoff::Tab::id says which tab).
    [[nodiscard]] static handoff::State handoff(const Model& m);
    /// A model taken over from a hand-off: the same shells (Adopt, not Spawn).
    /// (By value: each tab's pack moves into it, never copied.)
    [[nodiscard]] static std::pair<Model, Cmd> adopt(handoff::State h, std::int64_t now_ms);
    /// Saved state into a model; tab k (counting across windows) adopts
    /// `adopted[k]` when it holds a terminal, else starts a new shell. Tab
    /// k's output: `packs[k]` when it's a toe pack, else its saved screen.
    [[nodiscard]] static std::pair<Model, Cmd> from_saved(const proto::Saved& st, const std::vector<Adopted>& adopted, std::int64_t now_ms,
                                                          const proto::SavedRecency* recent = nullptr, std::vector<TabId>* made = nullptr,
                                                          std::vector<std::string>* packs = nullptr);

    static Sub subscribe(const Model&);
    static auto subs_key(const Model& m) {
        bool any = false;
        for (const auto& [_, c] : m.clients) any = any || c.dirty || c.behind || c.follow || c.rejoin || c.wants_size || !c.scroll_waits.empty() || c.live_ask;
        any = any || !m.restarting.empty() || m.resuming > 0;
        // (tabs whose history cap lags the budget: re-capped a few a tick)
        return std::tuple{any || m.recap_pending > 0 || m.history_for != m.tabs.size(), m.dirty || !m.changed.empty(),
                          m.layout_dirty || m.screen_dirty, !m.tabs.empty(), !m.stale.empty(), !m.unfed.empty(), !m.spawn_later.empty()};
    }

    // Host events become messages one-to-one; signals are left to jaal's
    // default (terminate/interrupt/hangup end the run, release() hangs up).
    template <class E>
        requires std::constructible_from<Msg, E>
    static std::optional<Msg> on(const Model&, const E& e) { return Msg{e}; }
    static std::optional<Msg> on(const Model&, maya::sig) { return std::nullopt; }
};

/// Run the server. `handoff_fd` >= 0: take over from the zero that exec'd
/// this one (its windows, shells and socket; zero/server/handoff.hpp).
int run_server(bool foreground, int handoff_fd = -1);

}  // namespace zero::server
