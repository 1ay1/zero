#pragma once
// zero's UI: the inline tab bar, and the panel that hangs off it. Both are
// laid out with maya (flexbox, borders, gradients) and land in a Canvas --
// cells plus a hit map built from maya's paint-time hit regions -- so a mouse
// click resolves to exactly what was drawn under it, and zero can place the
// result at any row of a terminal it shares with the program.

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "zero/proto/protocol.hpp"

namespace zero::ui {

// ── what a cell does when clicked ─────────────────────────────────────────
enum class Hit : std::uint8_t {
    none,
    logo,        // the ⚡ window pill: opens / closes the panel
    tab,         // index = tab, in this window
    tab_close,   // the ✕ a hovered tab shows, index = tab
    add,         // ＋ new tab
    row,         // panel list row, index = item (see panel_items)
    row_rename,  // the ✎ on a row
    row_close,   // the ✕ on a row
    new_row,     // "＋ New window" row
    btn_new, btn_rename, btn_detach, btn_keys, btn_close,
    confirm_yes, confirm_no, confirm_keep,
    input,       // the text field
    list,        // background of the list (for the wheel)
    action,      // a key-binding chip on the armed bar, index = keys::Action
    btn_window,  // ＋ Window
    btn_settings,   // ⚙ Settings
    setting,        // a settings row, index = row
    setting_choice, // one of its choices, index = row * 64 + choice
    preview,        // the live preview: click to zoom it (and, zoomed, to open)
    search,         // the ⌕ field in the title: start searching
    found,          // a search result, index = result
    zoom_prev,      // zoomed: the ‹ handle (the tab before)
    zoom_next,      // zoomed: the › handle (the tab after)
    zoom_to,        // zoomed tab-menu row or chip: preview/open this item
    card,           // a window's preview: one of its tabs' cards, index = item (a click opens it)
    native_setup,   // settings: set up the terminal's native scrollback (or copy how)
    theme,          // the gallery: a theme's row, index = its place in the filtered list
    btn_theme,      // settings: the theme's name -- opens the gallery
    setting_section,  // settings: a section in the sidebar, index = section
    setting_reset,    // settings: ↺ back to the default, index = row
    btn_edit_config,  // settings: open zero.vibe in your editor, in a new tab
    bar_close_yes,    // the bar asking to close a tab: Close
    bar_close_no,     //   ...and Keep
    bar_close_keep,   //   ...or Keep running (hidden)
    fit,              // "↕ 80×24": the tab has another terminal's size; click: this one's
    buffer,           // the buffer picker: show buffer `index` (its id) in the focused frame
};
struct Target {
    Hit hit = Hit::none;
    int index = -1;
    constexpr bool operator==(const Target&) const = default;
};

struct Style {
    std::uint32_t fg = 0xcdd6f4, bg = 0x1e1e2e;
    bool bold = false, dim = false, italic = false, underline = false;
    constexpr bool operator==(const Style&) const = default;
};

/// The terminal shows 256 colours, not 24-bit (macOS Terminal before
/// macOS 26): every Canvas draws in the nearest palette colours instead.
void set_colors_256(bool on) noexcept;
[[nodiscard]] bool colors_256() noexcept;
/// Does the terminal (its TERM_PROGRAM and COLORTERM) need it?
[[nodiscard]] bool wants_256(std::string_view term_program, std::string_view colorterm) noexcept;

class Canvas {
public:
    Canvas() = default;
    Canvas(int w, int h, Style fill);
    [[nodiscard]] int width() const noexcept { return w_; }
    [[nodiscard]] int height() const noexcept { return h_; }
    /// Write text at (x, y), clipped to `max_x` (exclusive). Returns the
    /// column after the last cell written.
    int text(int x, int y, std::string_view s, Style st, Target t = {}, int max_x = -1);
    void fill(int x, int y, int w, Style st, Target t = {});
    void hit_rect(int x, int y, int w, int h, Target t);
    /// Put one cell (`width` 2: a wide glyph, its right half follows).
    void put(int x, int y, char32_t cp, int width, Style st);
    /// Recolour foregrounds / backgrounds along a horizontal gradient.
    void tint_fg(int x, int y, int w, std::uint32_t from, std::uint32_t to);
    void tint_bg(int x, int y, int w, std::uint32_t from, std::uint32_t to);
    /// Fade the rect's chosen edges into `into` (3 cells deep): where content
    /// goes on past the rect.
    void fade(int x, int y, int w, int h, std::uint32_t into, bool left, bool right, bool top, bool bottom);
    [[nodiscard]] char32_t cp_at(int x, int y) const;
    void recolor(int x, int y, std::uint32_t fg, std::uint32_t bg);
    /// A selected cell (its colours swapped), a linked one (underlined).
    void invert(int x, int y);
    void underline(int x, int y);
    /// Copy `src` (cells and hits) onto this canvas at (x, y).
    void blit(const Canvas& src, int x, int y);
    /// Darken the rect toward `into` by `t` (0..1): shadows, dimming.
    void shade(int x, int y, int w, int h, std::uint32_t into, float t);
    [[nodiscard]] Target hit(int x, int y) const;
    /// Bytes that draw the canvas with its top-left at screen row `row0`
    /// (0-based), column 0 -- maya's (maya::placed). Assumes origin mode
    /// off and a plain state.
    [[nodiscard]] std::string render(int row0) const;
    /// Only the rows that differ from `prev` (drawn at the same place):
    /// what changes when the selection moves, not the whole window again.
    [[nodiscard]] std::string render_diff(const Canvas& prev, int row0) const;

    /// One cell, as maya reads it.
    struct Cell {
        char32_t cp = U' ';
        std::uint8_t width = 1;  // 0 = right half of a wide glyph
        Style st;
        constexpr bool operator==(const Cell&) const = default;
    };

private:
    int w_ = 0, h_ = 0;
    std::vector<Cell> cells_;
    std::vector<Target> hits_;
};

/// Display width of UTF-8 text in cells.
[[nodiscard]] int text_width(std::string_view s);

/// A path in at most `w` cells, keeping what tells folders apart -- the
/// end: "~/Projects/zero" → "~/P/zero" → "~/…/zero" → "…ero".
[[nodiscard]] std::string fit_path(std::string_view path, int w);

// ── windows and tabs, as the panel lists them ─────────────────────────────
// One row per window; under it its tabs, a split tab's frames under the
// tab, then -- when it has any no tab shows on its own -- its shells.
struct Item {
    int window = -1;  // index into Windows::list
    int tab = -1;     // index into that window's tabs; -1: the window's own row
    int machine = -1; // a machine you reach with zero ssh (index into the machines), after the windows
    int remote = -1;  // one of that machine's windows (index), under it
    int frame = -1;   // one of the tab's frames (index into TabInfo::frames)
    int shell = -1;   // one of the window's shells no tab shows alone: hidden, or only in frames (index into WindowInfo::buffers)
    [[nodiscard]] bool is_window() const { return machine < 0 && window >= 0 && tab < 0 && shell < 0; }
    [[nodiscard]] bool is_tab() const { return machine < 0 && tab >= 0 && frame < 0; }
    [[nodiscard]] bool is_frame() const { return machine < 0 && frame >= 0; }
    [[nodiscard]] bool is_shell() const { return machine < 0 && shell >= 0; }
};
/// The machines of the menu: where `zero ssh` has taken you, and what's
/// running there (asked over ssh in the background when the menu opens).
struct RemoteWin {
    std::string name, detail;           // "far", "2 tabs · open"
    std::vector<std::string> tabs;      // "label  ~/cwd"
    std::vector<proto::TabInfo> cards;  // the same, as tabs with their last lines (shown as cards)
};
struct Machine {
    std::string host, window, when;
    std::string status;                 // "checking…", "unreachable", "" (answered)
    std::vector<RemoteWin> windows;
};
[[nodiscard]] std::vector<Item> panel_items(const proto::Windows& w, const std::vector<Machine>& machines = {},
                                                  std::uint32_t only_window = 0);  // non-zero: that window alone, no machines

// ── the bar ───────────────────────────────────────────────────────────────
/// A tab whose output came this recently is "streaming": its spinner turns.
inline constexpr std::int64_t kLiveMs = 1500;

struct BarView {
    bool menu_word = true;         // say "menu" after the prefix chip (just attached, or under the pointer)
    const proto::WindowInfo* window = nullptr;  // this terminal's window
    std::uint32_t current_tab = 0;
    std::string_view tab_pill = "folder";  // the pill's automatic label: folder, program, or title
    bool active = false;           // the panel is open: interactive styling
    Target hover;                  // under the mouse
    const std::map<std::uint32_t, std::int64_t>* seen = nullptr;  // tab -> last active_ms seen
    const std::map<std::uint32_t, std::int64_t>* heard = nullptr; // tab -> when new output last came (now_ms's clock)
    std::int64_t now_ms = 0;       // for "output is arriving right now"
    char prefix = 'b';
    std::string_view clock;        // "14:32", empty for none
    std::string_view toast;        // a passing message, shown on the right
    bool lent = false;             // the mouse is lent to the terminal (native scrollback)
    bool armed = false;            // the prefix was pressed: the bar shows what keys do
    int picking = 0;               // ⌃B w: the frames' key labels show; the bar says what to press
    const proto::TabInfo* confirm = nullptr;  // closing this busy tab: the bar asks
    bool confirm_frame = false;    // ...only its focused frame (End it / Hide it)
    bool confirm_keep = false;     // ...offering Keep running (the window has another tab)
    int hidden = 0;                // the window's hidden shells (the ◫ chip; 0: none)
    int drag_from = -1, drag_to = -1;  // a tab being dragged: from its index to a position
    bool nested = false;           // a zero runs in the current tab: the prefix is its
    bool split_only_hidden = true; // the current tab isn't split: hide pane-only keys
    float shine = -1.f;            // a light crossing the window chip, 0..1 (< 0: none)
    bool other_sized = false;      // the tab has another terminal's size...
    proto::Size other_size{};      // ...this one
    int others = 0;                // other terminals showing this window
    std::uint32_t accent = 0xcba6f7, accent2 = 0xf5c2e7;
};
[[nodiscard]] Canvas bar(const BarView& v, int width);

// ── the panel ─────────────────────────────────────────────────────────────
enum class PanelMode : std::uint8_t { list, input_new, input_rename, confirm_close, keys, settings, search, themes };

/// Explicit context for a shell row; callers should not have to infer fields from a separator-packed string.
struct ShellDetails {
    std::string status, home, title, process, folder;
    std::int64_t created_ms = 0;
};

/// One search result: a window, a tab, an action or a setting -- with what
/// clicking it (or ↵) does, so every kind runs through the same path.
struct Found {
    enum class Kind : std::uint8_t { window, tab, action, setting, machine, buffer } kind = Kind::action;
    std::string title, detail;
    std::string about;                // longer, for the preview side (settings: what it does)
    ShellDetails shell;               // shell rows: status, home, process, title, folder and creation time
    std::string glyph;                // overrides the kind's glyph (shells: ● running, ○ hidden)
    std::vector<std::uint16_t> hits;  // byte offsets in `title` that matched
    Target target;                    // what it does
    int item = -1;                    // windows and tabs: their panel row (for the preview)
    int score = 0;
};

/// One row of the ⚙ page.
/// A choice's target index: row * kChoiceStride + choice (the themes run to hundreds).
inline constexpr int kChoiceStride = 1024;
struct SettingRow {
    std::string section;  // its group's title (a header shows where it changes)
    int sec = 0;          // ...and its index in PanelView::sections
    std::string label, help;
    std::vector<std::string> choices;
    int picked = 0;       // 0 is the default
    std::vector<std::uint32_t> swatches;  // per choice, for colour options
    std::vector<std::uint32_t> strip;     // a theme: the picked one's colours (a ramp of swatches, ‹ name ›)
};
/// A group of settings: a page of its own, with a place in the sidebar.
struct SettingSection {
    std::string key, title, short_title, icon, about;
    int changed = 0;  // its settings not at their default
};

struct PanelView {
    const proto::Windows* windows = nullptr;
    std::uint32_t current_window = 0, current_tab = 0;
    int selected = 0;              // 0..n-1 items, n = the "new window" row
    int scroll = 0;                // first list row shown
    Target hover;
    PanelMode mode = PanelMode::list;
    int target = -1;               // item being renamed / closed
    std::string_view input;        // the text field
    char prefix = 'b';
    std::int64_t now_ms = 0;
    float shine = -1.f;            // keys screen: where the light is on the logo, 0..1 (< 0: none)
    std::uint32_t accent = 0xcba6f7, accent2 = 0xf5c2e7;
    const std::vector<SettingRow>* settings = nullptr;
    const std::vector<SettingSection>* sections = nullptr;
    std::string_view settings_path;
    std::string_view settings_problem;  // the file didn't parse, or named something zero doesn't know
    // the terminal's native scrollback: how the wheel works here
    std::string_view term_name;         // "kitty", "WezTerm", ... (empty: unknown)
    int native_state = 0;               // 0 lend (no way to scroll it for us), 1 can be set up, 2 asking, 3 native
    bool zoom = false;             // the preview fills the panel
    int zoom_window = -1;          // ...a window's: every tab of it, as cards (`selected`: the card the keys are on)
    bool zoom_parent = false;      // zoomed on a tab from its window's cards (esc goes back to them)
    const std::vector<Found>* found = nullptr;  // search mode: the results
    bool stage = false;            // the selected tab fills the window, real size; the list floats over it
    const proto::ScreenShot* here = nullptr;  // this terminal's own screen (until the server's previews arrive)
    bool card = false;             // (internal) the floating list: no preview of its own
    const std::vector<Machine>* machines = nullptr;
    // themes mode (the gallery): `input` filters, `selected` / `scroll` index `themes`
    const std::vector<int>* themes = nullptr;  // indices into ui::themes(), as filtered
    int theme_saved = 0;                       // the one in the file (✓)
    bool pick_buffers = false;                 // ⌃B b: show a shell in this frame (the list: this window alone)
    std::uint32_t here_shell = 0;              // the shell in the focused frame (its row says "here")
};
/// Where things go in a panel of `width` x `height`, at any width: wide,
/// the list on the left and a live preview beside it; narrow, the preview stacks with the list.
struct PanelLayout {
    int list_w = 0, list_rows = 0, list_y = 1;   // list: columns, rows, and first panel row
    int pv_x = 0, pv_y = 0, pv_w = 0, pv_h = 0;  // the screen preview (0 x 0: none)
    bool stacked = false;            // preview and list share a column
    bool preview_above = false;      // shell picker: live screen above the list
};
[[nodiscard]] PanelLayout panel_layout(int width, int height, int items, bool zoom = false, bool shell_picker = false);
/// Rows the panel wants for this many list items, given the space.
[[nodiscard]] int panel_height(int items, int program_rows, int width, bool shell_picker = false);
/// How many list rows a panel of `width` x `height` shows.
[[nodiscard]] int panel_list_rows(int height, int width = 0, int items = 0, bool shell_picker = false);
[[nodiscard]] Canvas panel(const PanelView& v, int width, int height);

/// How a window's tabs lay out as cards in a W x H area: `cols` per row, and
/// (too many to read) `slots` cards and a "+N more" one. The client steps
/// ←→↑↓ through them with the same shape the view draws.
struct GridShape {
    int cols = 1, slots = 0;
    bool overflow = false;
};
[[nodiscard]] GridShape grid_shape(int total, int W, int H);
/// Zoomed on a window: where its cards go in a `W` x `H` window.
struct GridArea {
    int x = 0, y = 0, w = 0, h = 0;
};
[[nodiscard]] GridArea zoom_grid_area(int W, int H);

/// Staged: where the floating list sits on a `width` x `height` stage.
struct CardRect {
    int x = 0, y = 0, w = 0, h = 0;
};
/// `compact`: a window's row is selected, its tabs' cards take the room above. `full_width`: the fullscreen panel uses every terminal column.
[[nodiscard]] CardRect stage_card(int width, int height, int items, bool compact = false, bool full_width = false);
/// A terminal big enough to stage the preview behind the menu.
[[nodiscard]] constexpr bool can_stage(int cols, int rows) { return cols >= 60 && rows >= 14; }

/// Fullscreen scrolling: a tab's history (`hv`), `width` x `height`, in its
/// own colours on the terminal's default ones, with a pill saying where you
/// are and how to get back.
/// `query` is the search being typed (`typing`), else the last one.
[[nodiscard]] Canvas history(const proto::HistoryView& hv, int width, int height, std::uint32_t accent, std::string_view query = {},
                             bool typing = false, const std::function<void(Canvas&)>& mark = {}, bool news = false);
[[nodiscard]] Canvas history_frame(const proto::HistoryView& hv, const proto::ScreenShot& background, int width, int height,
                                  int x, int y, int frame_width, int frame_height, std::uint32_t accent,
                                  std::string_view query = {}, bool typing = false,
                                  const std::function<void(Canvas&)>& mark = {}, bool news = false);

}  // namespace zero::ui
