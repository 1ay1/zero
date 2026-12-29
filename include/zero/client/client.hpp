#pragma once
// The zero client as a jaal program.
//
// The program writes the terminal directly (see client/outer.hpp), so its
// output lands in the terminal's own scrollback. zero draws an inline tab bar
// right under the program's content and, on request (⌃A, or a click on the
// bar), a panel that drops down from it. zero holds the mouse so the bar is
// always clickable; programs that want the mouse get it re-encoded, the
// wheel lends the mouse back to the terminal for native scrollback, and a
// drag over a plain shell selects and copies (OSC 52).

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <maya/runtime.hpp>  // the runtime, through maya: zero -> maya -> jaal

#include "zero/client/outer.hpp"
#include "zero/client/settings.hpp"
#include "zero/proto/protocol.hpp"
#include "zero/ui/inline.hpp"
#include "zero/ui/theme.hpp"

namespace zero::client {

// ── host → program ────────────────────────────────────────────────────────
struct Stdin      { std::string bytes; std::int64_t now_ms = 0; };
struct FromServer { proto::ServerMsg msg; std::int64_t now_ms = 0; };
struct Winch      { proto::Size size; };
struct ResizeAnswer { std::uint64_t gen = 0; };  // the terminal didn't say where its cursor went after a resize: go on without
struct ServerLost { std::string why; };
struct EscTimeout {};
struct Tick       { std::int64_t now_ms = 0; };
struct Recapture  { std::uint64_t gen = 0; };  // lend-the-mouse timer ran out
struct Pulse      { std::int64_t now_ms = 0; bool menu = false; bool bar = false; }; // menu: the menu's second; bar: a spinner to stop
struct FocusStayed {};  // this terminal came into focus a moment ago and kept it: it's the one in use
struct HistoryAgain {};  // output came while the history shows: its view again, not more often than that
struct ClickEnd   { std::uint64_t gen = 0; };  // a lone click on the history, not the start of a double one: back to live
struct ConfigCheck {};  // look at the config file: saved since?
struct ProbeEnd {};     // the terminal didn't answer every attach question in time: go with what it said
struct ClipRead   { std::uint32_t id = 0; std::vector<std::pair<std::string, std::string>> items; };  // what the desktop's tool read: type, bytes
struct ClipLate   { std::uint32_t id = 0; };  // the terminal didn't answer a question about its clipboard
struct ReplyFlush { std::uint64_t gen = 0; };  // what looked like the start of a terminal reply never finished: it was typing

// ── program → host ────────────────────────────────────────────────────────
// The terminal is maya's (a maya::shared_host): bytes for it go out as
// maya::Relay, in order -- the program's output and zero's own drawing alike.
using WriteTty = maya::Relay;
struct Send     { proto::ClientMsg msg; };
// restore: bytes that give the tty back; exec: what to run in this terminal next (the new zero, on a restart);
// keep: an upgrade in place -- the terminal goes to `exec` as it is (no restore, no reset, no word)
struct Farewell { std::string text; std::string restore = {}; std::vector<std::string> exec = {}; bool keep = false; };
struct Remember { std::string path; std::string text; };          // write a small file (the resume token's window)
struct OpenUrl  { std::string url; };                             // open a link with the desktop's handler, detached
struct Clipboard { std::string text; std::vector<std::string> argv = {}; };  // put it on this machine's clipboard, detached: with `argv`, else the usual (pbcopy)

using clipboard = maya::pure_fx<Clipboard, "clipboard">;
using write_tty = maya::relay;
using to_server = maya::pure_fx<Send, "to_server">;
using farewell  = maya::pure_fx<Farewell, "farewell">;
using open_url  = maya::pure_fx<OpenUrl, "open_url">;
using remember  = maya::pure_fx<Remember, "remember">;

struct Client {
    struct Model {
        Outer outer;
        Settings settings;            // ⚙: loaded at start, saved on every change
        bool prefix_forced = false;   // --prefix / ZERO_PREFIX given: the setting can't override it
        proto::Windows windows;       // every window and its tabs
        std::uint32_t window = 0;     // this terminal's window
        std::string window_name;
        std::uint32_t tab = 0;        // the tab it shows
        char prefix = 'a';
        bool armed = false;           // the prefix was pressed
        std::uint32_t confirm_tab = 0;  // a busy tab closed from the bar: the bar asks first (0: no)
        bool confirm_frame = false;     // ...only its focused frame (End it / Hide it)
        bool in_paste = false;        // inside a bracketed paste: no prefix detection
        std::string key_rest;         // a half-received key / mouse sequence (panel open)
        std::int64_t now_ms = 0;
        std::string notify_style;     // OSC flavour for desktop notifications
        std::map<std::uint32_t, std::int64_t> seen;  // tab -> active_ms when last viewed
        std::map<std::uint32_t, std::int64_t> heard; // tab -> when (our clock) new output was last reported

        // the panel
        bool open = false;
        ui::PanelMode mode = ui::PanelMode::list;
        int selected = 0, scroll = 0, target = -1;
        std::string input;
        ui::Target hover;
        int panel_top = 0, panel_h = 0;  // rows the panel covers
        bool panel_pinned = false;       // it needed more room than the floating bar left: the bar's on the last row while it's open
        std::uint32_t watch_sent = 0;    // the window whose live previews the server sends (the one the menu looks at)
        int scroll_off = 0, scroll_total = 0;
        bool history = false;            // the tab's history is shown (scrolled, or searching)
        bool split = false;              // the tab shown is split into frames (fullscreen while it is)
        bool history_in_frame = false;   // a split frame's history, kept inside that frame
        int history_x = 0, history_y = 0, history_w = 0, history_h = 0;
        proto::Sizing sizing{};          // the tab's size: this terminal's, or another one's (Sizing)
        std::int64_t late_cpr_until = 0;    // the attach-time cursor reply may still arrive (not typing)
        std::uint32_t colors_told = 0;      // the terminal's colours (maya's generation) the server was last sent
        bool held_lost = false;             // output past what is held back was dropped: the screen is drawn again from the server when the program shows
        int late_cpr_more = 0;              // ...and this many after it (the cluster probe asks twice)
        // Inline, after the terminal resized: where its cursor went (CPR) says
        // how many rows it really pushed or pulled -- the mirror only knows
        // the program's lines, not your scrollback from before zero. Output
        // waits meanwhile, so the answer and the mirror describe one moment.
        bool kitty = false;           // the terminal answered the kitty graphics query: pictures in split frames (proto::Pixels)
        bool pics_hidden = false;     // a panel or the history covers the frames: their pictures are off until it closes
        proto::Pixels pixels{};       // ...what the server was last told of its cell
        bool answers_cursor = false;  // the terminal answered "where's the cursor?" when zero started
        struct ResizeWait {
            int queries = 0;          // cursor questions asked, not answered yet
            std::uint64_t gen = 0;
            int moved = 0;            // the mirror's measure, every resize since the last told
            int answered_row = -1;    // the terminal's cursor row, as it said last
            int expect_row = 0;       // ...and where the mirror's reflow put it
        } resize_wait;
        // Attaching: zero asked the terminal where the cursor is and what it
        // can do (XTVERSION, DECRQM); until the answers are in, input is
        // collected here and the window isn't asked for yet.
        struct Asking {
            bool on = false;
            int cprs = 1;        // cursor reports to wait for: 2 when the cluster probe went out (its two ends)
            std::string got;     // what came in meanwhile (answers, and anything typed)
            proto::Hello hello;  // to send once it's settled (with the cursor row)
            proto::Size full{};
        } asking;
        // The start of what may be a terminal's reply (to zero's questions,
        // or to a program's that ran before it here), held until it ends --
        // a reply is never typing -- or until a moment passes and it wasn't one.
        std::string reply_hold;
        std::uint64_t reply_gen = 0;
        std::int64_t mouse_tail_until = 0;  // a split mouse report's start was dropped: its tail isn't typing
        int mouse_tail_fields = 0;          // ...and how many b;x;y fields that tail has
        std::int64_t resize_until = 0;   // ⌃A Shift+arrow: more Shift+arrows until then keep resizing
        std::string find;                // searching the history for this
        bool find_typing = false;        // ...and it's being typed
        std::int64_t find_at = -1;       // the row of the match we're on
        std::optional<std::string> nested_held;  // a prefix held for a zero inside this tab (is a second coming?)
        std::uint64_t nested_gen = 0;            // which hold the release timer belongs to
        // what a confirm / rename in the panel is about, by identity (the
        // list's rows can move under it as listings arrive)
        std::uint32_t target_tab = 0;
        int target_frame = -1;           // ...a frame of target_tab (index in its layout order)
        std::uint32_t target_window = 0;
        std::vector<ui::Found> found;    // search: the results, best first
        bool picking_frame = false;      // ⌃A w: the frames' key labels show; the next key picks one

        // what's on screen, for hit testing
        ui::Canvas bar_cv, panel_cv;
        std::string bar_toast;           // the toast bar_cv was laid out with
        std::string toast;
        // output that arrived while the panel covered the program's rows
        std::string held_output;

        // the mouse, in live mode (zero holds it; see Outer::set_capture)
        ui::Target bar_hover;            // what the pointer is over on the bar
        bool program_drag = false;       // a press went to the program: so do its motion and release
        int press_b = 0;                 // ...that press's button code (to release it if its release is lost)
        int tab_drag = -1, tab_drop = -1;  // a pressed tab, and where an active drag would land
        bool tab_drag_active = false;
        int tab_press_x = -1, tab_press_y = -1;  // pointer position when the tab was pressed
        bool selecting = false;          // left-drag over the program: zero's own selection
        bool selected_any = false;       // a selection is painted
        Outer::Span sel, sel_anchor;
        std::string sel_text;            // what the painted selection says (it stays while the text does)
        std::uint64_t sel_pushed = 0;    // Outer::pushed_rows() when sel was placed: output moves it up
        bool sel_moved = false;          // this press has become a drag (one cell isn't a selection)
        // panes: the server says where a press may select (FrameSelect); until it does, where it went
        bool frame_down = false;          // the left button is held (in split mode)
        std::uint32_t frame_seq = 0;      // the latest left press's number (FrameSelect answers it)
        bool frame_up = false;            // ...let go before the answer came (select, then finish at once)
        int frame_px = -1, frame_py = -1;  // where it was pressed (0-based)
        int frame_lx = -1, frame_ly = -1;  // where the pointer is now
        int frame_top = 0, frame_bottom = 0;  // the selecting pane's rows
        std::string clip;                // the last text zero copied: a middle click pastes it
        bool clip_here = false;          // ...and you haven't left this terminal since (nothing was selected elsewhere)
        // Programs' clipboard questions (program_clip.cpp), by the server's id
        struct ClipWait { bool kitty = false, write = false; std::vector<std::string> mimes = {}; std::string stored = {}, text = {}; };
        std::map<std::uint32_t, ClipWait> clip_waits;
        std::vector<std::uint32_t> clip52;  // asked of the terminal by OSC 52: it answers in order
        bool term_clip = false;             // the terminal speaks OSC 5522
        bool osc52_silent = false;          // it doesn't answer OSC 52 questions
        std::int64_t paste_key_ms = 0;      // when you last pressed a paste key
        std::optional<Outer::Link> link; // the link under the pointer, underlined
        // the same over the history view (fullscreen scrolling). Its rows are
        // kept as "row - offset": the same text wherever the view scrolls.
        std::optional<proto::HistoryView> hview;  // what the view shows
        ui::Canvas hist_cv;                       // as drawn (for diffs)
        bool hselecting = false, hselected = false, hmoved = false;
        Outer::Span hsel, hanchor;
        std::optional<Outer::Link> hlink;
        std::uint64_t hclick_gen = 0;             // which lone click ClickEnd belongs to
        bool hkeys = false;                       // selecting from the keyboard (shift+arrows)
        int hkey_r = 0, hkey_c = 0;               // its moving end (row: as hsel's)
        std::uint64_t hist_pushed = 0;            // the anchor scroll_off is counted against (HistoryView::pushed)
        bool hist_inflight = false, hist_stale = false;  // a view asked for; output came since (ask again)
        bool hist_moved = false;                  // ...scrolled since: ask for where it is now
        bool hist_asked_again = false;            // the view on its way was asked for because of output
        bool hist_paced = false;                  // asked again for output just now: HistoryAgain is on its way
        std::int64_t hist_at = 0;                 // hist_cv's first row, counted as the text is (up from `hist_pushed`'s 0)
        std::uint32_t hist_of = 0;                // the buffer the view is of (0: not said yet)
        bool hist_led = false;                    // Live view: another terminal scrolled it here (asking for it is no use of this one)
        /// A place in a buffer's history, kept while another is read.
        struct Reading {
            std::uint32_t of = 0;
            int off = 0, total = 0;
            std::uint64_t pushed = 0;
            std::string find = {};
            std::int64_t find_at = -1;
            proto::Size screen{};                     // the terminal's size `view` was drawn at
            std::optional<proto::HistoryView> view = {};  // as last shown (a frame's stays on screen beside the one read)
        };
        std::vector<Reading> hist_others;         // the tab's other frames that are scrolled back
        std::vector<Reading> hist_leaving;        // where you read when ⌃A or the bar took you live: if that leaves the tab, its place
        std::map<std::uint32_t, std::vector<Reading>> hist_left;  // tab -> its places when you left it (the one being read last)
        bool hist_unseen = false;                 // back on such a tab: its screen hasn't come yet
        bool hist_settle = false;                 // the next view drawn is another buffer's: what was held goes under it first
        std::string pointer;             // the pointer shape zero asked for (OSC 22), "" = the terminal's
        std::int64_t last_click_ms = 0;  // double / triple click
        int last_click_x = -1, last_click_y = -1, clicks = 0;
        std::uint64_t lend_gen = 0;      // which lend the Recapture timer belongs to
        bool lent = false;               // zero holds the mouse, but lent it to the terminal for the wheel
        // the config file, watched: saved from an editor, applied at once
        std::uint64_t config_stamp = 0;
        std::string config_problem;      // what's wrong with it, shown on the settings page
        int lend_ms = 0;                 // how long the current lend lasts (grows while you keep scrolling)
        std::int64_t lend_back_ms = 0;   // when the timer last took the mouse back (steady clock), 0 = not by the timer
        std::uint32_t word_win = 0;      // the window the bar last said "menu" for
        std::int64_t word_until = 0;     // steady ms: until then, the bar says "⌃A menu"
        int classic_down = -1;           // the classic mouse encoding: the button a release is of
        bool orphan_release = false;     // the mouse just came back: a lone release is a click cut in two
        std::int64_t orphan_until_ms = 0;  // ...until then (steady clock)
        // The hand-off (docs/inline-mouse.md 3.3): whether the last lend ended
        // by the timer (a tick right after: still scrolling, lend longer).
        bool lend_timed_out = false;
        // The terminal's view is known to be at the bottom (attach, typing): a
        // wheel-down there has nothing to scroll -- no reason to lend.
        bool view_bottom = true;
        std::int64_t bottom_down_ms = 0;  // a wheel-down ignored there (a second, quickly: lend anyway)
        bool clock_started = false;      // the first welcome's timers (the config watch) started
        bool welcome = false;
        bool keys_direct = false;        // help or settings opened by itself (⌃A ?, ⌃A o, the tour): esc closes it, not back to the list
        bool rename_direct = false;      // the rename was opened by itself (⌃A ,): ↵ or esc closes the menu
        bool search_direct = false;      // find was opened by itself (⌃A /): esc closes the menu, not back to the map
        std::string tour_path;           // the first zero ever: the help screen once, then this file says so ("": not this time)
        bool painted = false;            // the window's first repaint has arrived            // bare `zero`: offer the other windows on the first listing
        // The server is restarting (an upgrade): what's typed waits here, and
        // this terminal becomes `restarting` (the new zero) when it goes.
        std::string restarting;
        bool restart_in_use = true;
        std::uint16_t restart_tab = 0;
        std::string typed_hold;
        // Became the new zero in place: the screen is as it was (the server
        // repaints the tab's rows over it); these many top rows are the
        // terminal's own; say so once the window's back.
        bool resume = false;
        int resume_keep = 0;
        bool resume_in_use = true;
        std::uint16_t resume_tab = 0;
        std::string resumed_from;        // the version before ("": the same)
        std::string version;             // this zero's
    };

    using Msg = std::variant<Stdin, FromServer, Winch, ServerLost, EscTimeout, Tick, Recapture, Pulse, ClickEnd, HistoryAgain, ConfigCheck, ProbeEnd, ReplyFlush, FocusStayed, ResizeAnswer, ClipRead, ClipLate>;
    // jaal wants the effect row sorted by name.
    using Cmd = maya::Cmd<Msg, clipboard, farewell, open_url, write_tty /* maya::relay */, remember, to_server>;

    static Cmd update(Model&, Stdin);
    static Cmd update(Model&, FromServer);
    static Cmd update(Model&, Winch);
    static Cmd update(Model&, ServerLost);
    static Cmd update(Model&, EscTimeout);
    static Cmd update(Model&, Tick);
    static Cmd update(Model&, Recapture);
    static Cmd update(Model&, Pulse);
    static Cmd update(Model&, FocusStayed);
    static Cmd update(Model&, ClickEnd);
    static Cmd update(Model&, HistoryAgain);
    static Cmd update(Model&, ConfigCheck);
    static Cmd update(Model&, ProbeEnd);
    static Cmd update(Model&, ResizeAnswer);
    static Cmd update(Model&, ReplyFlush);
    static Cmd update(Model&, ClipRead);
    static Cmd update(Model&, ClipLate);

    template <class E>
        requires std::constructible_from<Msg, E>
    static std::optional<Msg> on(const Model&, const E& e) { return Msg{e}; }
    static std::optional<Msg> on(const Model&, maya::sig) { return std::nullopt; }
    // The terminal, as maya's shared host reports it.
    static std::optional<Msg> on(const Model&, const maya::TtyInput& e) { return Msg{Stdin{e.bytes, e.at_ms}}; }
    static std::optional<Msg> on(const Model&, const maya::TtyResize& e) {
        return Msg{Winch{proto::Size{static_cast<std::uint16_t>(e.cols), static_cast<std::uint16_t>(e.rows)}}};
    }
    static std::optional<Msg> on(const Model&, const maya::TtyGone&) { return std::nullopt; }  // (the host ends the run)
};

/// Does this terminal draw 24-bit colour? COLORTERM says so where it's set,
/// but it doesn't cross ssh -- and one that doesn't is drawn the nearest of
/// 256 (ui::nearest_colors). So the terminal is asked: a colour only a 24-bit terminal
/// keeps is set, and the pen read back (DECRQSS). Sent between a cursor save
/// and its restore: the pen is as it was after.
inline constexpr std::string_view kAskTruecolor = "\x1b[48;2;1;2;3m\x1bP$qm\x1b\\\x1b[49m";
/// Its answer (`DCS 1 $ r ... m ST`) with that colour in it, however the
/// terminal spells one (48;2;1;2;3, 48:2:1:2:3, 48:2::1:2:3).
[[nodiscard]] inline bool says_truecolor(std::string_view r) {
    if (!r.starts_with("\x1bP1$r")) return false;
    std::string pen;
    for (const char ch : r.substr(5)) {
        const char c = ch == ':' ? ';' : ch;
        if (c == ';' && !pen.empty() && pen.back() == ';') continue;
        pen += c;
    }
    const auto at = pen.find("48;2;1;2;3");
    return at != pen.npos && (at == 0 || pen[at - 1] == ';') && at + 10 < pen.size() && (pen[at + 10] == ';' || pen[at + 10] == 'm');
}
/// ...or its name (XTVERSION) is one that does: the terminals that keep
/// TERM=xterm-256color and answer no such question.
[[nodiscard]] inline bool truecolor_by_name(std::string_view version) {
    for (const std::string_view name : {"kitty", "ghostty", "WezTerm", "foot", "iTerm2", "contour", "Konsole", "VTE", "xterm.js", "mintty", "tmux", "Zellij", "toe"})
        if (version.starts_with(name)) return true;
    return false;
}

struct AttachOptions {
    std::string window;
    bool create = true;
    char prefix = 0;  // 0: from settings
    std::uint32_t history = 0;
    std::vector<std::string> command;
    std::string version; // this zero's (said after an upgrade in place)
};

/// Open a window in this terminal (starting the server if needed).
int attach(const AttachOptions& opt);

}  // namespace zero::client
