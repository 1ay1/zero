#pragma once
// The zero protocol: every message either side can send, as plain types.
//
// The encoding is derived from these declarations (proto/wire.hpp), and so is
// the handshake fingerprint: change a field here and old/new binaries refuse
// each other at connect time with a clear message instead of misparsing.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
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

/// THE rule for how a terminal shows a tab. Fullscreen -- zero's alternate
/// screen, filling your terminal -- when the Mode setting says so, or when the
/// tab has several frames (they need the terminal screen). Otherwise inline:
/// under your prompt, in your terminal's own scrollback. Splitting fills the
/// screen; returning to one frame comes back inline, per tab. Client and server
/// both decide from the same two facts (the setting, the tab's shape) with
/// this, so they never disagree about what the terminal is showing.
[[nodiscard]] constexpr bool shows_fullscreen(bool mode_fullscreen, bool split) noexcept { return mode_fullscreen || split; }

struct Hello {
    HelloMode mode = HelloMode::attach;
    Size size{};
    std::string window;         // empty: most recently used window (even if open elsewhere), or a new one
    bool create = true;         // create `window` if it doesn't exist
    std::string cwd;            // for a created window's first tab
    std::string term;           // the client's $TERM, exported into new tabs
    std::string colorterm;      // the client's $COLORTERM
    std::uint32_t history = 0;  // scrollback rows to replay on attach, inline; 0 = all
    bool fullscreen = false;    // the Mode setting (see shows_fullscreen)
    std::int32_t cursor_row = -1;  // inline: the row the terminal's cursor is on (a new tab starts there); -1 unknown
    std::vector<std::string> command = {};  // for a created window's first tab; empty = login shell
    // This terminal's identity, for recording which window it last showed.
    // Bare `zero` chooses the most recently used window globally, not by place.
    std::string place = {};
    // An upgrade in place: this terminal showed the window a moment ago, in
    // a zero that restarted -- every byte of it is on screen already. The
    // tab's rows are repainted where they are (to know them again), nothing
    // streamed, no divider.
    bool resume = false;
    std::int32_t keep_rows = 0;  // resume: the top rows that are the terminal's own (from before zero)
    bool in_use = true;          // resume: this terminal was the one in use (it sized the tab)
    std::uint16_t tab_at = 0;    // resume: the tab it showed, by its place in the window (from 1; 0: the window's)
    // The file mode mask this terminal's shell has (POSIX umask): what a new
    // tab's shell starts with. 0xFFFF: not known.
    std::uint16_t umask = 0xFFFF;
    // This terminal's environment (sys::terminal_env: KEY=VALUE): what a new
    // tab's shell starts with, and what running ones are told of where you
    // sit. Empty: not known (Windows).
    std::vector<std::string> env = {};
    bool live_view = false;     // the Live view setting (see Follow)
};
struct Input   { std::string bytes; };
/// This terminal's look, for what the server draws into it (the divider a
/// tab switch writes into your scrollback): zero's theme, as colours.
struct Look    { std::uint32_t accent = 0, accent2 = 0, on_accent = 0, rule = 0, dim = 0; };
/// Direct input. A tab with one frame: may this terminal write its keys straight
/// to the tab's shell? The server answers DirectInput, carrying the shell's
/// terminal (SCM_RIGHTS), once every Input this client sent before has reached
/// the shell -- so nothing is ever reordered. One less hop per keystroke.
struct WantDirect { std::uint32_t tab = 0; };
/// Keys went straight to the shell, or the terminal came into focus, or its
/// "fit" chip was clicked: this terminal is the one in use, in charge of the
/// tab's size (what an Input says too). At most a couple a second.
struct Typed   {};
/// The server is restarting (Restarting): this terminal sent all it had and
/// stopped; it's ready to go.
struct RestartReady {};
struct Resize  {
    Size size{};
    std::int16_t moved = 0;  // inline: how the terminal's own reflow moved its screen: rows pushed into its scrollback (> 0), pulled down (< 0)
};
struct SelectTab { std::uint32_t tab = 0; };            // a tab of my window
struct NewTab    { std::string cwd; std::vector<std::string> command; };  // in my window; empty cwd: the current tab's
struct NewWindow { std::string name; std::string cwd; std::vector<std::string> command; };  // detached; empty name: auto
struct Open      { std::string window; };               // show that window in this terminal instead
struct Rename    { std::uint32_t tab = 0; std::string window; std::string to; };  // tab: that tab, else window (empty: mine)
struct Close     { std::uint32_t tab = 0; std::string window; };  // tab: that tab, else the whole window (empty: mine); its shells end
struct Cycle     { std::int8_t dir = 1; };              // tabs: +1 next, -1 previous, 0 last-used
struct Detach  {};
struct List    {};
struct Redraw  {};                                      // repaint my screen in place
struct Shutdown {};
struct Watch   { bool on = false; std::uint32_t window = 0; };  // the panel is open: live previews of that window's tabs (0: mine; kWatchAll: every window's)
inline constexpr std::uint32_t kWatchAll = 0xffffffffu;
struct MoveTab { std::uint32_t tab = 0; std::uint32_t to = 0; };  // reorder: tab to position `to` in its window
struct SetMode  { bool fullscreen = false, live_view = false; };  // the Mode setting changed (see shows_fullscreen), or Live view (see Follow)
// Frames (fullscreen while a tab has more than one): in my tab, the focused frame.
struct Split { bool down = false; std::vector<std::string> command; };  // new frame, a new shell in the focused frame's folder (`command`: that instead)
struct FocusFrame { std::int8_t dir = 0; std::uint8_t number = 0; };  // 0 left, 1 right, 2 up, 3 down; number: 1-based layout position instead
struct CloseFrame { std::uint32_t tab = 0; std::uint8_t number = 0; };  // tab: that tab's frame `number` (1-based, layout order) instead of the focused one; the frame's shell ends
struct ZoomFrame  {};                                     // the focused frame fills the tab (again: back)
struct ResizeFrame { std::int8_t dir = 0; };             // the focused frame's border that way moves that way (0 ← 1 → 2 ↑ 3 ↓)
struct FrameMouse { std::int32_t b = 0, x = 0, y = 0; bool release = false; std::uint32_t seq = 0; };  // SGR, 1-based, in my tab's area; seq: the press's (echoed in FrameSelect)
/// Scroll a split tab's history from the frame under the pointer, even while history is already open.
struct FrameWheel { std::int32_t x = 0, y = 0, delta = 0; };
/// Local terminal actions such as native scrollback still make this client the size owner.
struct Use {};
/// ⌃A w: every frame of my tab shows its one-key label (1–9, then a–z through 35), big, over it (on) until
/// a key picks one or lets go (off).
struct ShowNumbers { bool on = false; };
// Show the tab's history, `offset` rows up. With `find`: highlight it in
// view, and with dir +1 (older) / -1 (newer) jump to the next match from
// row `from` (-1: from the bottom of the view, inclusive -- search as you type).
// `pushed`: the HistoryView::pushed `offset` was counted against (0 = now) --
// output or a rewrap since then moved the text, and the server moves `offset` with it.
// `again`: nobody scrolled -- the view asks for itself anew (output came): not a use of this terminal.
// `tab`: the tab it's about (0: the one shown) -- this terminal has left it meanwhile: nothing. `of`: the
// frame's buffer read (HistoryView::of; 0: the focused one's).
struct Scroll  { std::int32_t offset = 0; std::uint16_t rows = 0; std::string find; std::int8_t dir = 0; std::int64_t from = -1; std::uint64_t pushed = 0; bool again = false; std::uint32_t tab = 0, of = 0; };

/// Live view: this terminal took `tab` back to live (`of`: only that frame's
/// buffer; 0: all of it) -- so do the others that show it (Follow).
struct ScrollEnd { std::uint32_t tab = 0, of = 0; };

/// What this terminal can show beyond text: its cell in pixels, and whether it
/// draws kitty graphics (it answered the query). Sent after Hello and again
/// when its cell changes (a font size). 0 x 0, or no kitty: pictures in a
/// frame stay unseen (a program's own pass through, one frame, as ever).
struct Pixels { std::uint16_t cell_w = 0, cell_h = 0; bool kitty = false; };

/// The ids zero gives the pictures it puts on a terminal start here (a program's
/// own are small): an answer carrying one is zero's to take, not the program's.
inline constexpr std::uint32_t kPictureIdBase = 0x5a000000u;

/// The terminal refused picture `id` (an error answer: it was never there, was
/// freed to make room, didn't take the pixels). The server sends it again.
struct PictureLost { std::uint32_t id = 0; };

/// This terminal's own colours, as it answered OSC 10 / 11 / 4: what a program
/// in a tab hears when it asks for them (nvim's background, a TUI's tints and
/// fades), instead of a scheme the server made up. 0xRRGGBB, or kNoRgb where
/// the terminal didn't say. Sent when the answer comes, and again if it changes.
inline constexpr std::uint32_t kNoRgb = 0xFFFFFFFFu;
struct Colors { std::uint32_t fg = kNoRgb, bg = kNoRgb; std::vector<std::uint32_t> palette; };  // palette: slots 0-15

/// What this terminal says about its clipboard, for a program in a tab, as
/// terminal bytes. `id`: the answer to that ClipAsk or ClipPut (an OSC 5522
/// answer comes in packets, each its own message; the server puts the
/// program's id back. An OSC 52 one: the text itself). 0: a paste, to a program with paste events on (mode 5522) -- the
/// types on the clipboard, not its text.
struct ClipReply { std::uint32_t id = 0; std::string bytes; };

using ClientMsg = std::variant<Hello, Input, Resize, SelectTab, NewTab, NewWindow, Open, Rename, Close, Cycle,
                               Detach, List, Redraw, Shutdown, Watch, MoveTab, SetMode, Scroll, Split, FocusFrame,
                               CloseFrame, ZoomFrame, FrameMouse, ResizeFrame, WantDirect, Typed, Look, RestartReady,
                               ShowNumbers, FrameWheel, Use, Pixels, PictureLost, Colors, ClipReply, ScrollEnd>;

// ── server → client ───────────────────────────────────────────────────────

/// A run of cells in one style, for previews. Colours are 0xRRGGBB, or
/// kDefaultColor for the terminal's own default (the viewer picks it).
inline constexpr std::uint32_t kDefaultColor = 0x1000000;
enum RunAttr : std::uint8_t { run_bold = 1, run_dim = 2, run_italic = 4, run_underline = 8, run_strike = 16, run_reverse = 32, run_overline = 64 };
struct Run {
    std::string text;
    std::uint32_t fg = kDefaultColor, bg = kDefaultColor;
    std::uint8_t attr = 0;
    std::string link = {};  // the OSC 8 hyperlink these cells carry, if any (history views)
    std::uint8_t ul = 0;               // how the underline is drawn: SGR 4:N (0/1 single, 2 double, 3 curly, 4 dotted, 5 dashed)
    std::uint32_t ul_color = kDefaultColor;  // ...and in what colour (the text's, when default)
};
/// What a tab's screen shows right now: its rows (trailing blanks trimmed)
/// and where the cursor is. Sent only to terminals with the panel open.
struct ScreenShot {
    std::vector<std::vector<Run>> rows;
    std::vector<std::uint8_t> wrapped;  // per row: 1 if it goes on into the next (soft wrap); may be empty
    std::uint16_t cols = 0;          // the tab's width
    std::uint16_t cursor_row = 0, cursor_col = 0;
    bool cursor = false;             // shown
};

struct TabInfo {
    std::uint32_t id = 0;
    std::string name;            // set by the user; empty: automatic
    std::string label;           // what to show: the name, else the program, else the directory
    std::string title;           // OSC 0/2 from the program
    std::string cwd;             // OSC 7, when the shell reports it
    Size size{};
    std::int64_t created_ms = 0;
    std::int64_t active_ms = 0;  // last output
    std::int64_t quiet_ms = -1;  // how long since output nobody was watching came (an age: no clocks to agree); -1 never
    bool bell = false;           // rang while nobody was looking
    std::uint8_t done = 0;       // a command finished while nobody was looking: 1 ok, 2 failed
    bool nested = false;         // a zero runs in it (you ssh'd to a machine with zero): its keys go there
    std::uint8_t panes = 1;      // its frames
    bool zoomed = false;         // ...one of them filling the tab
    bool alt_screen = false;     // a full-screen program is running
    bool running = false;        // a command is running (OSC 133)
    std::string command;         // the last (or running) command line, when the shell marks them
    std::int16_t exit = -1;      // its exit code; -1: running or unknown
    std::int64_t started_ms = 0; // when it started, on the CLIENT's clock (the client sets it from took_ms)
    std::int64_t took_ms = 0;    // how long it ran -- so far, while running
    std::string program;         // the pty's foreground process ("vim", "cargo")
    ScreenShot screen;           // empty unless this terminal is watching
    bool any_busy = false;          // something runs in one of its frames (closing it asks)
    std::vector<std::uint32_t> frames;  // several frames: each one's shell id, in layout order (the menu lists them)
    std::vector<std::string> frame_labels;  // ...and what each is called, as the bar names a tab
    std::vector<std::uint8_t> frame_running;  // ...2: something runs in it (●), 1: a program sits open (an editor), 0: idle; non-zero: closing asks
    std::uint8_t focus_frame = 0;   // ...which one has the keys (its place, 0-based)
};

struct WindowInfo {
    std::uint32_t id = 0;
    std::string name;
    std::uint32_t clients = 0;   // terminals showing it
    std::int64_t created_ms = 0;
    std::int64_t active_ms = 0;  // last output in any of its tabs
    std::uint32_t active = 0;    // the tab it shows
    std::vector<TabInfo> tabs;   // in order
};

struct Attached {
    std::uint32_t window = 0;
    std::string name;            // the window's
    std::uint32_t tab = 0;
    bool split = false;          // the tab has multiple frames and fills the terminal screen
    bool own = false;            // a bare `zero` returned to a window this terminal has shown before: no picker
};
/// Two terminals of different sizes show one window: the tab can have only
/// one size, the one of the terminal in use. The others mirror it (cropped
/// to the cursor, or with room to spare) until they're used: a key, focus,
/// a click on the bar's chip. Sent when any of it changes.
struct Sizing {
    std::uint32_t tab = 0;
    bool here = true;            // the tab has this terminal's size
    Size size{};                 // the tab's size
    std::uint8_t others = 0;     // other terminals showing this window
    constexpr bool operator==(const Sizing&) const = default;
};
/// The tab this terminal shows gained or lost frames; a split fills the
/// terminal screen, while one frame is inline again.
struct TabShape { std::uint32_t tab = 0; bool split = false; };
/// Granted (see WantDirect): the tab's shell's terminal rides with this frame
/// as a file descriptor. Stop using it the moment the tab shown changes or splits.
struct DirectInput { std::uint32_t tab = 0; };
struct Output   { std::string bytes; };  // write these to the terminal, verbatim
struct Windows  { std::vector<WindowInfo> list; };
enum class Level : std::uint8_t { info, success, warning, error };
struct Notice   { Level level = Level::info; std::string where; std::string text; };  // where: "window · tab"
struct Bye      { std::string reason; bool ended = false; };
/// The tab's history, for zero's own scrolling (fullscreen mode): rows
/// starting `offset` rows above the live screen, and how many there are.
struct Mark { std::uint16_t row = 0, col = 0, len = 0; bool current = false; };
struct HistoryView {
    ScreenShot shot;
    std::int32_t offset = 0;
    std::int32_t total = 0;
    std::string find;              // the search, echoed
    std::vector<Mark> marks;       // its matches in view
    std::int64_t match = -1;       // the row of the match jumped to (send it back as `from`)
    bool missed = false;           // a jump was asked for and found nothing
    std::uint64_t pushed = 0;      // where this terminal's place is counted from: the text it reads is (this - an earlier one's) rows further up now, less when negative (an anchor: see Scroll)
    std::uint32_t of = 0;          // the buffer it is the history of (0: the one asked for isn't shown any more)
    std::int32_t x = 0, y = 0, w = 0, h = 0;  // a split tab's: its frame's rectangle (0-based, in the tab's area); w 0: the whole tab
    bool hidden = false;           // that frame is on no row of this terminal (it shows a part of a larger tab): nothing to draw
};

/// Live view (the setting): another terminal scrolled what this one shows --
/// go there too. Buffer `of` of `tab` is read `offset` rows up, counted
/// against `pushed` as in Scroll; 0: it is live again (`of` 0: all of the tab).
struct Follow { std::uint32_t tab = 0, of = 0; std::int32_t offset = 0; std::uint64_t pushed = 0; };

/// The wheel over a frame whose program doesn't use the mouse: scroll its
/// history (that frame is focused already; `of`: the buffer it shows).
struct Wheel { std::int32_t delta = 0; std::uint32_t of = 0; };
/// A left press in a frame whose program doesn't use the mouse (or with
/// shift): select there, within the frame's rectangle (0-based, in the tab's area).
struct FrameSelect { std::int32_t x = 0, y = 0, w = 0, h = 0; std::uint32_t seq = 0; };

/// The server is about to restart as `exe` (an upgrade) and keep everything:
/// it stops here, after every byte this terminal is owed. Send what's left,
/// say RestartReady, then hold the keys -- when the connection closes,
/// become `exe` in this same terminal and come back with Hello::resume.
/// An empty `exe`: never mind (it couldn't), carry on.
/// in_use: this terminal sizes its tab; tab_at: that tab's place in the window (from 1). It comes back so.
struct Restarting { std::string exe; bool in_use = true; std::uint16_t tab_at = 0; };

/// Some tabs printed, rang, finished a command or changed their title --
/// nothing else changed: just those tabs (Windows comes when the list
/// itself changes). What it carries replaces what the terminal has for each
/// tab except its place, name and label. Costs what changed, not what exists.
struct TabsChanged { std::vector<TabInfo> tabs; };

/// A program in a tab reads the clipboard (OSC 52 ?, OSC 5522 read) or puts
/// something on it. The clipboard is the terminal's in use: it is asked or
/// told there -- whichever tab or frame the program is in, shown or not --
/// and answers with ClipReply. `kitty`: OSC 5522 (any MIME type), else OSC 52
/// (text; a put is answered by nothing).
struct ClipAsk {
    std::uint32_t id = 0;
    bool kitty = false, primary = false;
    std::string targets;             // OSC 52: as asked
    std::vector<std::string> mimes;  // OSC 5522: the types wanted ("." asks which there are)
    std::string pw, name;            // OSC 5522: the password of a paste just made, or of a program allowed before
    std::string stored;              // OSC 52: what the program put there itself, for a terminal that won't say
};
struct ClipItem { std::string mime, bytes; };
struct ClipPut {
    std::uint32_t id = 0;  // 0: OSC 52
    bool primary = false;
    std::vector<ClipItem> items;
    std::vector<ClipItem> aliases;  // mime: the alias, bytes: the type it names
    std::string pw, name;
};

using ServerMsg = std::variant<Attached, Output, Windows, Notice, Bye, HistoryView, Wheel, FrameSelect, TabShape, DirectInput, Sizing, Restarting, TabsChanged, ClipAsk, ClipPut, Follow>;

// ── saved state ───────────────────────────────────────────────────────────
// What survives the server: written as it changes, read when it starts, so
// a reboot or a crash brings every window back -- each tab a fresh shell in
// the same folder, its old output still there above the prompt.

struct SavedTab {
    std::int32_t pane_of = -1;         // a frame of that tab (index in the window's list); -1: a tab
    std::string layout;                // a split tab's frame layout: "|50(#0,-50(#1,#2))", #k = index in the list
    std::string name;                  // as the user named it
    std::string cwd;
    std::vector<std::string> command;  // what it was started with (empty: login shell)
    Size size{};
    std::string screen;                // its history and screen, as terminal bytes
};
struct SavedWindow {
    std::string name;
    std::uint32_t active = 0;          // index into tabs
    std::string term, colorterm;       // what its tabs were started for
    std::vector<SavedTab> tabs;
};
struct Saved {
    std::int64_t saved_ms = 0;
    std::vector<SavedWindow> windows;
};
inline constexpr char kSavedMagic[8] = {'z', 'e', 'r', 'o', 's', 't', '0', '1'};
inline constexpr std::uint64_t kSavedFingerprint = wire::fingerprint<Saved>();

/// After the Saved frame, optionally: where you left off -- how recently each
/// window was used, and which terminals last showed it (Hello::place). A
/// trailer of its own (magic, fingerprint, frame), so a file without it, or
/// with one a newer zero wrote, still restores every window.
struct SavedRecent {
    std::uint64_t used = 0;            // the MRU clock: higher, more recent
    std::vector<std::string> places;   // terminals it was last shown in, oldest first
    std::vector<std::string> running;  // per saved tab (Saved order): what ran in it ("": a shell at its prompt)
};
struct SavedRecency {
    std::vector<SavedRecent> windows;  // one per Saved::windows, in order
};
inline constexpr char kRecencyMagic[8] = {'z', 'e', 'r', 'o', 'r', 'c', '0', '1'};
inline constexpr std::uint64_t kRecencyFingerprint = wire::fingerprint<SavedRecency>();

/// After that, optionally: each tab's output as a toe pack (toe/term/pack.hpp:
/// its cells, read back without parsing), in Saved order -- magic, a u32
/// count, then a u32 length and the bytes for each (0: none, use its screen).
/// Raw, not a frame: the background writer copies each pack once, straight
/// in. A zero that doesn't know it restores each tab from its screen.
inline constexpr char kPacksMagic[8] = {'z', 'e', 'r', 'o', 'p', 'k', '0', '1'};

// ── handshake ─────────────────────────────────────────────────────────────
// Before any frame, each side writes 16 raw bytes: the magic, then the
// fingerprint of both message sets. Raw bytes, so a changed Hello can't
// break the check that's meant to catch a changed Hello.

inline constexpr char kMagic[8] = {'z', 'e', 'r', 'o', 'p', 'r', '0', '\n'};
inline constexpr std::uint64_t kFingerprint =
    wire::fingerprint<ClientMsg>() * 31u ^ wire::fingerprint<ServerMsg>();

static_assert(wire::Wire<ClientMsg> && wire::Wire<ServerMsg>);

/// The 16 bytes each side writes first: kMagic, then kFingerprint (LE).
[[nodiscard]] inline std::string greeting() {
    std::string h(kMagic, sizeof kMagic);
    const auto fp = wire::to_le(kFingerprint);
    h.append(reinterpret_cast<const char*>(&fp), sizeof fp);
    return h;
}

// ── hand-off ─────────────────────────────────────────────────────────────────────
// FROZEN, unlike everything above: a client of ANY version may ask a server
// of any version to hand its windows over to another zero binary (an
// upgrade, `zero restart-server`). In place of the greeting it writes
// kHandoffMagic, the binary's path length (u64 LE), and the path. The server
// execs that binary with its shells and sockets (zero/server/handoff.hpp)
// and the connection closes; nothing else is said.
inline constexpr char kHandoffMagic[8] = {'z', 'e', 'r', 'o', 'h', 'o', 'f', '1'};
inline constexpr std::size_t kHandoffPathMax = 4096;

[[nodiscard]] inline std::string handoff_request(std::string_view exe) {
    std::string r(kHandoffMagic, sizeof kHandoffMagic);
    const auto n = wire::to_le(static_cast<std::uint64_t>(exe.size()));
    r.append(reinterpret_cast<const char*>(&n), sizeof n);
    r.append(exe);
    return r;
}

}  // namespace zero::proto
