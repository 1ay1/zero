#pragma once
// What zero shows of a tab, and when. The bytes are toe's: painting a
// screen (toe/term/paint.hpp), framing and spotting queries
// (toe/vt/sequence.hpp), the mouse (toe/input/mouse.hpp). Here: how much
// history to replay, where a pane sits, the window's name in its title.
//
// zero's whole trick: the outer terminal is NOT a canvas zero repaints (that
// is what breaks scrollback in tmux/screen). Live output goes to it verbatim,
// so lines scroll into the terminal's OWN scrollback. These functions are only
// for re-synchronising a terminal with a tab: attach, switch, a client
// that fell behind. They stream history as ordinary lines (so it lands in
// native scrollback, soft wraps intact so the terminal can reflow it), then
// the live screen, then the modes the program had set.

#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

#include "zero/proto/protocol.hpp"

namespace toe::term {
struct Model;
}

namespace zero::term {

/// The first screen row's absolute line, before a resize (pass it to
/// rows_moved_by_resize after).
[[nodiscard]] std::int64_t screen_top(const toe::term::Model& m);
/// How a resize moved the screen against its history: > 0, that many of the
/// screen's rows went up into the scrollback; < 0, that many scrollback rows
/// were pulled down onto the screen. (Reflow included: lines rewrapped
/// narrower take more rows.)
[[nodiscard]] int rows_moved_by_resize(const toe::term::Model& m, std::int64_t old_top);

struct SnapshotOptions {
    /// Wipe the terminal's screen AND scrollback first. Only for zero's own
    /// alternate screen (fullscreen mode): inline, the terminal's scrollback
    /// is yours and is never cleared -- what was there scrolls up instead.
    bool clear_scrollback = false;
    /// History rows to replay; 0 = all of it.
    std::uint32_t history = 0;
    /// ...and at most about this many bytes of it (0: no cap), the newest:
    /// a terminal parses every byte before it shows the tab, and a full-screen
    /// program's history can be tens of megabytes. A dim line says how many
    /// older lines stayed behind (zero's own history view has them).
    std::size_t max_bytes = 0;
    /// Replay history from this absolute row on (the rows this terminal
    /// hasn't been shown yet); -1: by `history`.
    std::int64_t from_abs = -1;
    /// The terminal already shows the tab as it is (a fresh tab started
    /// right at the terminal's cursor): no replay, just modes and cursor.
    bool in_place = false;
    /// Repaint the screen where it is (no lines streamed, scrollback untouched):
    /// the terminal shows this tab already, its rows need painting again.
    bool repaint = false;
    /// ...from this screen row down: the rows above are the terminal's own
    /// (what was there before zero, not scrolled away yet) -- never painted.
    int repaint_from = 0;
    /// Back inline after fullscreen (a split joined, the Mode setting): the
    /// terminal's screen still shows the tab as it was, from row `from_abs`.
    /// Paint from the top of the screen over it, in place, and carry on: what
    /// came meanwhile scrolls into the terminal's scrollback, once.
    bool resume = false;
    /// A line first, between what was there and this tab (a switch): terminal
    /// bytes, styled by the caller.
    std::string divider = {};
    /// Prefix for the window title ("[name] "), empty for none.
    std::string title_prefix = {};
};

/// Full resync: history + screen + modes + cursor. Wrapped in synchronized
/// output so it lands as one frame.
[[nodiscard]] std::string render_full(const toe::term::Model& m, const SnapshotOptions& opt);

/// The part of a tab a smaller terminal shows: its first row and column there.
struct View {
    int top = 0, left = 0;
    bool operator==(const View&) const = default;
};

/// Where a terminal of `size` that shows `at` of a tab of size `tab` has to go
/// for (row, col), the cursor, to be on it: `at` itself when it is already.
[[nodiscard]] View view_with(View at, proto::Size size, proto::Size tab, int row, int col);

/// Repaint just the visible grid in place (absolute positioning, no
/// scrolling), cropped/padded to `size`. Never touches scrollback: safe for a
/// mirror client of another size, or after an overlay was drawn over a
/// full-screen program. `seen`: as paint_region's -- only the rows that changed.
/// `at`: the part to show (a cursor outside it isn't drawn). `shift`: as paint_region's.
[[nodiscard]] std::string render_viewport(const toe::term::Model& m, proto::Size size, View at = {}, std::vector<std::uint64_t>* seen = nullptr, bool shift = false,
                                          std::vector<toe::term::Cell>* cells = nullptr);

/// Bytes that rebuild the tab in a fresh model of its size: its history and
/// screen, the alternate screen a full-screen program shows, its modes,
/// scroll region, cursor, pen and title. What a server handing over to
/// another zero sends each tab as (zero/server/handoff.hpp).
[[nodiscard]] std::string rebuild(const toe::term::Model& m);

/// The last `n` non-blank lines of the screen as plain text, for previews.
[[nodiscard]] std::vector<std::string> plain_tail(const toe::term::Model& m, int n, int max_cols);

/// The visible screen as styled runs, for live previews: at most `max_rows`
/// rows (those around the cursor when there are more), `max_cols` columns,
/// trailing blank rows and cells dropped. Palette colours are resolved
/// (Catppuccin Mocha for 0-15, the xterm cube and greys above).
[[nodiscard]] proto::ScreenShot screen_shot(const toe::term::Model& m, int max_rows, int max_cols);

/// The row a view `rows` tall starts at when it isn't scrolled back: the live
/// screen's first, or -- a view shorter than that -- the one that has its last in it.
[[nodiscard]] std::int64_t history_base(const toe::term::Model& m, int rows);

/// `rows` rows of history and screen, starting `offset` rows above
/// history_base (clamped), as styled runs. `total` gets how many rows
/// there are above it (the most `offset` can be).
[[nodiscard]] proto::ScreenShot history_shot(const toe::term::Model& m, int& offset, int rows, int max_cols, int& total);

/// What some rows say, to find them again when the program has printed all of
/// it anew at another width (a TUI that keeps its history in the scrollback
/// clears that and writes it again): letters and digits only, so where the
/// lines break and what is drawn around them makes no difference.
struct SaidText {
    std::string text;
    std::vector<std::uint32_t> rows;  // where each row starts in it
};
[[nodiscard]] SaidText said_text(const toe::term::Model& m, std::int64_t first, int rows);
/// The row where that text starts now, of several the one nearest `about`; -1: not there.
[[nodiscard]] std::int64_t find_said(const toe::term::Model& m, const SaidText& said, std::int64_t about);

/// Search the tab's history and screen for `needle` (case-insensitive
/// unless it has a capital), from absolute row `from` (-1: the last row)
/// towards older rows (dir > 0) or newer ones (dir < 0); `inclusive`:
/// `from` itself counts. The row it's on, or -1; `col` gets the column.
[[nodiscard]] std::int64_t find_row(const toe::term::Model& m, std::string_view needle, std::int64_t from, int dir, bool inclusive, int& col);
/// Every occurrence of `needle` in absolute rows [first, first + n).
[[nodiscard]] std::vector<proto::Mark> find_marks(const toe::term::Model& m, std::string_view needle, std::int64_t first, int n);
/// Absolute row of the top of the live screen (0 on the alternate screen).
[[nodiscard]] std::int64_t live_top(const toe::term::Model& m);

/// A tab's output as plain terminal lines (SGR colours kept, no cursor
/// moves, no modes): its last `max_lines` of history and screen, trailing
/// blank lines dropped. Feeding it to a fresh terminal shows the same text,
/// ready for a new prompt under it -- how a tab comes back after a restart.
[[nodiscard]] std::string transcript(const toe::term::Model& m, int max_lines);

/// A tab's transcript kept up to date in pieces: lines that scrolled into
/// its history never change again (toe says when they're rewritten: a
/// resize, a clear), so each is packed once (toe::term::pack_row). update()
/// packs what came since, newest first, at most `budget` lines a call --
/// never a whole history at once -- and pack() assembles the tab's last
/// `max_lines` of history and its screen from them: what a save writes.
struct TranscriptCache {
    std::deque<std::string> lines;   // packed history rows, ending at the newest
    std::uint64_t pushed = 0, rewrites = 0;
    int cols = -1;
    /// Bring it up to `m`: true when it holds every history line wanted.
    bool update(const toe::term::Model& m, int max_lines, int budget);
    /// How many of the newest `max_lines` history rows it would have to
    /// pack to be up to `m` (all of them: it's of another history).
    [[nodiscard]] std::size_t missing(const toe::term::Model& m, int max_lines) const;
    /// The tab as a toe pack (call when update() said true; the primary
    /// screen only: on the alternate one, "" -- save its transcript()).
    [[nodiscard]] std::string pack(const toe::term::Model& m, int max_lines) const;
};

/// A fresh shell under a dead one's output (its screen just unpacked, cells
/// only): the cursor goes to the line under the last that has anything on
/// it, scrolling up if that's the bottom -- where transcript() leaves it.
void below_output(toe::term::Model& m);

// ── split panes: a pane's screen painted into a rectangle of the terminal ──

/// Paint the model's screen into the rectangle at (x, y), w x h cells
/// (0-based), clipped to it, never touching a cell outside (ECH, not EL).
/// `seen`: per-row versions already on the terminal; rows that haven't
/// changed are skipped, and it's updated (null: paint every row). `top`:
/// the first screen row shown (a frame shorter than the screen: cropped).
/// `shift`: the rectangle is as wide as the terminal and nothing else is drawn
/// on it, so rows that scrolled are moved there by the terminal, not sent
/// again (it leaves the scroll region reset; never on a primary screen, whose
/// scrollback a terminal could put them in).
/// `cells`: kept beside `seen`, what those rows hold on the terminal: a row
/// that changed is sent as the cells that differ, not whole.
[[nodiscard]] std::string paint_region(const toe::term::Model& m, int x, int y, int w, int h,
                                       std::vector<std::uint64_t>* seen = nullptr, int top = 0, bool shift = false,
                                       std::vector<toe::term::Cell>* cells = nullptr);
/// What the focused pane needs: the model's modes (keys, paste, mouse, cursor
/// shape, title) -- sent again only when they change -- and its cursor,
/// placed at (x, y) + its position.
[[nodiscard]] std::string frame_modes(const toe::term::Model& m, std::string_view title_prefix);
[[nodiscard]] std::string frame_cursor(const toe::term::Model& m, int x, int y);
/// The wheel over a full-screen program that doesn't take the mouse (less,
/// man): three arrow presses, as most terminals do -- spelled the way the
/// program's cursor-key mode wants (toe::encode_key).
[[nodiscard]] std::string wheel_keys(const toe::term::Model& m, bool down);

/// Repaint live rows [first, last] (0-based, inclusive) exactly as the model
/// holds them, with absolute positioning (origin mode must be off). Leaves
/// the pen at default. For putting back rows a UI was drawn over.
[[nodiscard]] std::string paint_rows(const toe::term::Model& m, int first, int last);

/// A stream selection over live rows, from (r0, c0) to (r1, c1) inclusive,
/// both 0-based, already ordered. `line` selects whole rows.
struct Selection {
    int r0 = 0, c0 = 0, r1 = 0, c1 = 0;
    bool block = false;  // the rectangle r0..r1 x c0..c1, not a stream
    int left = 0, right = -1;  // only these columns (a pane's); right < 0: the whole row
};
/// paint_rows over the selection's rows, its cells drawn highlighted.
[[nodiscard]] std::string paint_selection(const toe::term::Model& m, const Selection& s);
/// paint_rows over the span's rows, its cells underlined (a link under the pointer).
[[nodiscard]] std::string paint_underline(const toe::term::Model& m, const Selection& s);
/// The selected text: rows joined with '\n' (not across soft wraps),
/// trailing blanks dropped.
[[nodiscard]] std::string selection_text(const toe::term::Model& m, const Selection& s);
/// The word (non-blank run, or run of the same class) around (row, col).
[[nodiscard]] Selection word_at(const toe::term::Model& m, int row, int col);


// ── passthrough filter ────────────────────────────────────────────────────

/// Streams a program's output to the outer terminal unchanged EXCEPT:
///   - queries (DA, DSR/CPR, DECRQM, XTVERSION, kitty-keyboard query, colour
///     queries, DECRQSS, XTGETTCAP, window reports) are dropped: the server's
///     emulator answers them, and N attached terminals answering too would
///     put N replies in the program's input;
///   - the clipboard (OSC 52, OSC 5522) is dropped: the server passes it on
///     to the terminal in use (proto::ClipAsk, ClipPut);
///   - OSC 0/2 titles get the window prefix, so the window says where you are.
/// Escape sequences split across reads are held until complete.
class PassFilter {
public:
    void set_title_prefix(std::string p) { prefix_ = std::move(p); }
    void feed(std::string_view in, std::string& out);
    /// Drop any half-parsed sequence (after a resync).
    void reset() noexcept { pending_.clear(); }

private:
    bool emit_sequence(std::string_view seq, std::string& out);  // false: incomplete
    std::string prefix_;
    std::string pending_;
};

}  // namespace zero::term
