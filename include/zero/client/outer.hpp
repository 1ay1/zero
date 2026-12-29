#pragma once
// The OUTER terminal: the user's real terminal, as zero shares it with the
// program running in the tab it shows.
//
// Layout. The terminal has R rows. The program gets the top R-1 (its pty is
// one row shorter) and zero's tab bar sits right under the program's content,
// inline, pinning to row R once the screen is full. A scroll region 1..R-1
// keeps the program's scrolling above row R, and because that region is
// anchored at the top row, every terminal (xterm, kitty, Alacritty, VTE,
// Ghostty, WezTerm, foot) still saves the lines scrolled off it into its own
// scrollback. Native scrollback, native wheel, native selection.
//
// The mirror. A toe model of the outer terminal, fed every byte the program
// sends it but NOT zero's own drawing. So it always knows what the terminal
// would show without zero's UI, which is what lets zero:
//   - draw its UI and then restore the cursor, pen, charsets, margins,
//     origin and pending-wrap state exactly (toe::term::neutral_state /
//     paint_cursor_state, from Screen::cursor_state()), without touching
//     the program's DECSC slot;
//   - put back any rows a panel covered, cell for cell;
//   - notice when the program wrote over the bar (ED, DECALN, a rectangle
//     op) and redraw it.
//
// The rewrite. A handful of program controls mean "the whole screen", which
// on the outer terminal includes the bar row. They are narrowed to the
// program's rows: DECSTBM resets and oversized bottoms, absolute row
// addressing past the program's last row (CUP/HVP/VPA, VPR), and the region
// is put back after DECSTR/RIS. Everything else passes through untouched.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <maya/terminal/tty_modes.hpp>  // the real terminal's modes: maya's

#include "zero/proto/protocol.hpp"

namespace toe::term {
struct Model;
class Screen;
}  // namespace toe::term

namespace zero::client {

class Outer {
public:
    Outer();
    ~Outer();
    Outer(Outer&&) noexcept;
    Outer& operator=(Outer&&) noexcept;

    /// Fresh mirror for a terminal of `full` size. Returns the bytes that
    /// take over the terminal: make room for the bar below `cursor_row`
    /// (0-based row the shell left the cursor on), set the region, put the
    /// cursor back. `already`: an upgrade in place -- the zero before this
    /// one set the terminal up, and it shows what it should.
    [[nodiscard]] std::string attach(proto::Size full, int cursor_row, bool fullscreen = false, bool already = false);
    /// Fullscreen mode: zero takes the window (the terminal's alternate
    /// screen, so leaving puts back exactly what was there), the bar on the
    /// last row; the program's own alternate-screen switches become repaints
    /// and it can't clear the terminal's scrollback. Inline: under the prompt,
    /// output into native scrollback. Bytes that switch, live.
    [[nodiscard]] std::string set_fullscreen(bool on);
    [[nodiscard]] bool fullscreen() const noexcept { return fullscreen_; }
    /// The terminal was resized. Returns the bytes that re-establish the
    /// layout (the server then repaints the program rows).
    [[nodiscard]] std::string resize(proto::Size full);
    /// A new tab's resync is about to arrive: forget the old one.
    void reset_tab();
    /// Give the terminal back: drop the region, clear the bar row, leave the
    /// cursor where a shell prompt should go.
    [[nodiscard]] std::string detach();

    /// Program output -> the bytes to write to the terminal (rewritten
    /// where needed). Feeds the mirror. Holds back an incomplete trailing
    /// sequence until its next chunk.
    [[nodiscard]] std::string program(std::string_view bytes);
    /// The same, appended to `out` (the flood path: no string per read).
    void program_into(std::string& out, std::string_view bytes);

    /// Bracket zero's own drawing. `begin` hides the cursor and puts the
    /// terminal in a known state (origin off, IRM off, ASCII, plain pen);
    /// `end` restores exactly what the program had.
    /// Wrap one frame of output in synchronized output, unless the program
    /// is itself mid-frame (then its own end marker closes it).
    [[nodiscard]] std::string frame(std::string body) const;
    [[nodiscard]] std::string ui_begin() const;
    [[nodiscard]] std::string ui_end() const;
    /// Fullscreen, between the two above: the terminal shifts what it shows in
    /// rows [top, top + rows) down by `by` (up when negative), instead of being
    /// sent it again. Empty when it can't be done.
    [[nodiscard]] std::string shift_rows(int top, int rows, int by) const;
    /// Repaint program rows [top, bottom] (0-based) from the mirror.
    [[nodiscard]] std::string restore_rows(int top, int bottom) const;
    /// The mouse. zero owns the terminal's mouse reporting (any-motion, SGR)
    /// so the bar is clickable and hoverable at all times; the program's own
    /// mouse requests never reach the terminal -- the mirror records them and
    /// zero forwards events to the program in the mode and encoding it asked
    /// for (mouse_for_program). set_capture(false) lends the mouse back to
    /// the terminal (native wheel scrollback and selection) for a while.
    [[nodiscard]] std::string set_capture(bool on);
    [[nodiscard]] bool captured() const noexcept { return capture_; }
    /// How to ask this terminal for the mouse. `passive`: DECSET 2029 (the
    /// terminal keeps its wheel and selection, zero still gets clicks and
    /// motion -- nothing to lend, ever). `legacy`: the terminal has no SGR
    /// (the Linux console): ask in the classic encoding (zero decodes both).
    void set_mouse_protocol(bool passive, bool legacy) noexcept {
        passive_ = passive;
        modes_.set_passive_capable(passive);
        modes_.set_legacy_mouse(legacy);
    }
    [[nodiscard]] bool passive_mouse() const noexcept { return passive_; }
    void set_passive(bool on) noexcept {
        passive_ = on;
        modes_.set_passive_capable(on);
    }
    /// Held passively right now (the terminal keeps the wheel and selection).
    [[nodiscard]] bool grabbed_passive() const noexcept { return modes_.mouse() == maya::TtyModes::Mouse::passive; }
    /// The program's mouse wishes changed (it asked for the mouse, or a full
    /// screen came or went): re-ask the terminal in the right way.
    [[nodiscard]] std::string refresh_capture();
    /// zero itself wants the wheel right now (its menu, its history):
    /// no passive hold then -- the wheel must come to zero.
    void set_need_wheel(bool on) noexcept { need_wheel_ = on; }
    /// An SGR event (button code `b`, 1-based x/y) re-encoded for the
    /// program, or "" when its mouse mode doesn't report this kind of event.
    [[nodiscard]] std::string mouse_for_program(int b, int x, int y, bool release) const;

    /// zero's own selection over the program's rows (0-based, ordered).
    struct Span {
        int r0 = 0, c0 = 0, r1 = 0, c1 = 0;
        bool block = false;  // a rectangle (alt+drag), not a stream of text
        int left = 0, right = -1;  // only these columns (a pane's); right < 0: whole rows
        constexpr bool operator==(const Span&) const = default;
    };
    [[nodiscard]] std::string paint_selection(Span s) const;
    [[nodiscard]] std::string selection_text(Span s) const;
    [[nodiscard]] Span word_at(int row, int col) const;
    /// Row `row` goes on (soft-wrapped) into the next one.
    [[nodiscard]] bool wrapped(int row) const;
    /// Rows the program's output has scrolled off the top so far: what was
    /// on row r is on row r - (now - then) after it.
    [[nodiscard]] std::uint64_t pushed_rows() const;
    /// How the last resize moved the terminal's screen against its scrollback,
    /// as the mirror reflowed with it, the bar's own wrap included: rows
    /// pushed up (> 0) or pulled down (< 0). See term::rows_moved_by_resize.
    [[nodiscard]] int resize_moved() const noexcept { return resize_moved_; }
    /// The cursor's row right after the last resize, as the mirror reflowed:
    /// what the terminal should answer, asked before zero moves it.
    [[nodiscard]] int resize_row() const noexcept { return resize_row_; }

    /// A link under (row, col): an OSC 8 hyperlink, else a URL in the text.
    struct Link {
        std::string url;
        Span span;  // its cells on that row
        constexpr bool operator==(const Link&) const = default;
    };
    [[nodiscard]] std::optional<Link> link_at(int row, int col) const;
    [[nodiscard]] std::string paint_link(Span s) const;

    /// The bar is inline: it sits on the row right under the program's
    /// content (its lowest non-blank row, or the cursor), and pins to the
    /// last row once the screen is full. While it floats it is inside the
    /// program's rows, so before output that could reach it the bar is
    /// lifted (its row repainted from the mirror) and drawn again after.
    ///
    /// Needs drawing: never drawn, lifted, the content moved, or the program
    /// wrote over its row since the last ack_bar().
    [[nodiscard]] bool bar_damaged() const;
    /// Bytes (inside ui_begin/ui_end) that clear the bar's old row if it is
    /// about to move, then commit the new row. Call right before drawing it.
    [[nodiscard]] std::string place_bar();
    void ack_bar();
    /// Where the bar belongs now.
    [[nodiscard]] int want_bar_row() const;
    /// The bar floats above the last row.
    [[nodiscard]] bool bar_floating() const noexcept { return bar_ >= 0 && bar_ < full_.rows - 1; }
    /// Setting: keep the bar on the last row always, instead of inline.
    void set_pinned(bool p) noexcept { pinned_ = p; }

    [[nodiscard]] proto::Size full() const noexcept { return full_; }
    [[nodiscard]] proto::Size program_size() const noexcept {
        return {full_.cols, static_cast<std::uint16_t>(full_.rows > 1 ? full_.rows - 1 : 1)};
    }
    [[nodiscard]] int bar_row() const noexcept { return bar_ >= 0 ? bar_ : full_.rows - 1; }
    [[nodiscard]] const toe::term::Screen& screen() const;
    [[nodiscard]] const toe::term::Model* model() const noexcept { return m_.get(); }
    [[nodiscard]] bool program_wants_mouse() const;

    /// Inline, a new window starts right under your prompt, and the rows
    /// above it are the terminal's -- what you had there before zero (a
    /// neofetch, last command's output). zero never paints over them and
    /// never erases them: as output scrolls, they go up into the
    /// terminal's own scrollback like any line. Until then they're "foreign".
    void set_foreign(int rows);
    /// How many of the top rows are still foreign (0 once they scrolled off).
    [[nodiscard]] int foreign() const;
    /// zero needs the whole screen (its history view): the
    /// foreign rows go up into the terminal's scrollback first -- kept, a
    /// wheel tick away -- and the program's rows are painted where they
    /// belong. Empty if there's nothing to adopt.
    [[nodiscard]] std::string adopt();
    /// The terminal has `rows` more rows over the program's than the mirror
    /// (a resize pulled your older scrollback down): up into the scrollback
    /// again, in order, inside the region -- the bar never goes with them.
    [[nodiscard]] std::string push_up(int rows);
    /// Clear the terminal's rows under `row` (what a resize's reflow left of
    /// the bar there): the program has nothing there.
    [[nodiscard]] std::string erase_under(int row);
    /// Inline, zero needs the whole window for a moment (its history
    /// view): onto the terminal's alternate screen, where it
    /// paints over nothing of yours -- your screen and scrollback aren't
    /// touched, not by a line -- and off it again, which puts back exactly
    /// what was there. (Not when the window's already on it: fullscreen, or
    /// a program's own full screen.) Program output is held meanwhile.
    [[nodiscard]] std::string set_covered(bool on);
    [[nodiscard]] bool covered() const noexcept { return covered_; }

private:
    /// Tell the terminal the keyboard modes in effect (kitty flags, xterm
    /// modifyOtherKeys) if they changed: as plain sets, never a push, so the
    /// terminal's stack never holds anything a program could leave behind.
    [[nodiscard]] std::string sync_keyboard();
    [[nodiscard]] bool passive_ok() const;
    bool need_wheel_ = false;
    mutable bool drew_ = false;  // zero drew into the frame being built (ui_begin): frame() syncs it
    /// Where the program's own synchronized frame ended (its \e[?2026l), as
    /// program_into leaves it in the output for frame() to place: the end
    /// itself, or held until zero's drawing after it has landed. An APC
    /// string no terminal acts on, should one ever slip past frame().
    static constexpr std::string_view kProgramFrameEnd = "\x1b_zero:fe\x1b\\";
    void feed(std::string_view bytes);
    /// Program output that clears the screen or moves into the foreign rows
    /// makes them the program's (so zero gives them back like any other).
    void claim_foreign(std::string_view bytes);
    [[nodiscard]] std::string region_keeping_cursor() const;

    std::unique_ptr<toe::term::Model> m_;
    proto::Size full_{80, 24};
    std::string carry_;
    maya::TtyModes modes_;  // what the terminal has been told: the mouse, the keyboard (maya says it, once)
    std::uint64_t bar_ver_ = 0;
    int bar_ = -1;  // row the bar is drawn on, -1: not on screen
    bool capture_ = false;
    bool passive_ = false;  // set_mouse_protocol: the terminal has passive tracking, and it's on
    bool pinned_ = false;
    bool fullscreen_ = false;
    bool covered_ = false;
    int cover_bar_ = -1;  // where the bar was on your screen, under the cover
    int foreign_ = 0;                 // foreign rows when last counted
    std::uint64_t foreign_pushed_ = 0;  // the mirror's pushed_rows() then
    int resize_moved_ = 0;
    int resize_row_ = 0;
};

}  // namespace zero::client
