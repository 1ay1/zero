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
    confirm_yes, confirm_no,
    input,       // the text field
    list,        // background of the list (for the wheel)
    action,      // a key-binding chip on the armed bar, index = keys::Action
    btn_window,  // ＋ Window
    btn_settings,   // ⚙ Settings
    setting,        // a settings row, index = row
    setting_choice, // one of its choices, index = row * 64 + choice
    preview,        // the live preview: a click opens it
    search,         // the ⌕ field in the title: start searching
    found,          // a search result, index = result
    card,           // a window's preview: one of its tabs' cards, index = item (a click opens it)
    setting_section,  // settings: a section in the sidebar, index = section
    setting_reset,    // settings: ↺ back to the default, index = row
    btn_edit_config,  // settings: open zero.vibe in your editor, in a new tab
    bar_close_yes,    // the bar asking to close a tab: Close
    bar_close_no,     //   ...and Keep
    fit,              // "↕ 80×24": the tab has another terminal's size; click: this one's
};
struct Target {
    Hit hit = Hit::none;
    int index = -1;
    constexpr bool operator==(const Target&) const = default;
};

struct Style {
    std::uint32_t fg = 0xcdd6f4, bg = 0x1e1e2e;
    bool bold = false, dim = false, italic = false, underline = false;
    std::uint8_t underline_style = 0;  // SGR 4:N: 0/1 single, 2 double, 3 curly, 4 dotted, 5 dashed
    bool strike = false, overline = false;
    std::uint32_t underline_color = proto::kDefaultColor;  // the text's, when default
    constexpr bool operator==(const Style&) const = default;
};

/// The terminal shows 256 colours, not 24-bit (macOS Terminal before
/// macOS 26): every Canvas draws in the nearest palette colours instead, and
/// what programs drew goes through nearest_colors.
void set_colors_256(bool on) noexcept;
[[nodiscard]] bool colors_256() noexcept;
/// Does the terminal (its TERM_PROGRAM, COLORTERM and TERM) need it, as far as
/// it hasn't shown otherwise (says_truecolor)?
[[nodiscard]] bool wants_256(std::string_view term_program, std::string_view colorterm, std::string_view term = {}, bool over_ssh = false) noexcept;
/// Terminal output with every 24-bit colour in it made the nearest of the 256.
/// (Whole sequences: Outer keeps one cut in two until its end comes.)
[[nodiscard]] std::string nearest_colors(std::string bytes);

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
    /// A nonspacing mark (an accent) drawn on the glyph in cell (x, y); anything
    /// else (a joiner, a variation selector) is ignored.
    void mark(int x, int y, char32_t cp);
    void mark(int x, int y, std::string_view utf8);  // each code point of it
    /// Put one cell (`width` 2: a wide glyph, its right half follows).
    void put(int x, int y, char32_t cp, int width, Style st);
    /// One cluster (glyph::next): its base in `width` cells, and what joins it
    /// -- all of it on a terminal that draws clusters whole (glyph::clusters),
    /// only the accents otherwise.
    void put_glyph(int x, int y, char32_t cp, int width, std::string_view marks, Style st);
    /// Recolour foregrounds / backgrounds along a horizontal gradient.
    void tint_fg(int x, int y, int w, std::uint32_t from, std::uint32_t to);
    void tint_bg(int x, int y, int w, std::uint32_t from, std::uint32_t to);
    /// Fade the rect's chosen edges into `into` (3 cells deep): where content
    /// goes on past the rect.
    void fade(int x, int y, int w, int h, std::uint32_t into, bool left, bool right, bool top, bool bottom);
    [[nodiscard]] char32_t cp_at(int x, int y) const;
    [[nodiscard]] bool wide_at(int x, int y) const;  // the left half of a wide glyph is there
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
    /// Only the cells that differ from `prev` (drawn at the same place): each
    /// row from its first to its last -- what changes when the selection
    /// moves, not the whole window again.
    [[nodiscard]] std::string render_diff(const Canvas& prev, int row0) const;
    /// Rows [top, top + rows) as a terminal shifts them: down by `by` (up when
    /// negative), blank where they came from.
    void shift(int top, int rows, int by);

    /// One cell, as maya reads it.
    struct Cell {
        char32_t cp = U' ';
        std::uint8_t width = 1;  // 0 = right half of a wide glyph
        Style st;
        std::uint16_t tail = 0;  // the marks drawn on cp (an accent: width 0), interned; 0: none
        constexpr bool operator==(const Cell&) const = default;
    };

private:
    void join(int x, int y, std::string_view utf8);  // every code point of it, on the glyph in (x, y)
    int w_ = 0, h_ = 0;
    std::vector<Cell> cells_;
    std::vector<Target> hits_;
};

/// Display width of UTF-8 text in cells.
[[nodiscard]] int text_width(std::string_view s);

/// The next thing to draw or cut at: one code point, or on a terminal that draws
/// clusters whole (glyph::clusters) one cluster -- how many bytes, how many cells.
struct Unit { std::size_t len = 1; int width = 0; };
[[nodiscard]] Unit next_unit(std::string_view s, std::size_t i);

/// Text on its way to maya's layout (which counts code points, one cell each as
/// the table says): as zero will draw and count it. Where the terminal draws
/// clusters whole, a wide cluster goes in as ONE stand-in character that is
/// two cells wide (restored by `cluster_of` where the layout is read back);
/// where it doesn't, a flag is its letters and a skin tone is left out.
[[nodiscard]] std::string for_layout(std::string_view s);
/// What a stand-in of for_layout stands for: its base, and what joins it.
bool cluster_of(char32_t stand_in, char32_t& base, std::string_view& marks);

/// A path in at most `w` cells, keeping what tells folders apart -- the
/// end: "~/Projects/zero" → "~/P/zero" → "~/…/zero" → "…ero".
[[nodiscard]] std::string fit_path(std::string_view path, int w);

// ── windows and tabs, as the panel lists them ─────────────────────────────
// One row per window; under it its tabs, a split tab's frames under the tab.
struct Item {
    int window = -1;  // index into Windows::list
    int tab = -1;     // index into that window's tabs; -1: the window's own row
    int frame = -1;   // one of the tab's frames (index into TabInfo::frames)
    [[nodiscard]] bool is_window() const { return window >= 0 && tab < 0; }
    [[nodiscard]] bool is_tab() const { return tab >= 0 && frame < 0; }
    [[nodiscard]] bool is_frame() const { return frame >= 0; }
};
[[nodiscard]] std::vector<Item> panel_items(const proto::Windows& w,
                                            std::uint32_t only_window = 0);  // non-zero: that window alone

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
    char prefix = 'a';
    std::string_view toast;        // a passing message, shown on the right
    bool lent = false;             // the mouse is lent to the terminal (native scrollback)
    bool armed = false;            // the prefix was pressed: the bar shows what keys do
    int picking = 0;               // ⌃A w: the frames' key labels show; the bar says what to press
    const proto::TabInfo* confirm = nullptr;  // closing this busy tab: the bar asks
    bool confirm_frame = false;    // ...only its focused frame
    int drag_from = -1, drag_to = -1;  // a tab being dragged: from its index to a position
    bool nested = false;           // a zero runs in the current tab: the prefix is its
    bool split_only_hidden = true; // the current tab isn't split: hide pane-only keys
    bool other_sized = false;      // the tab has another terminal's size...
    proto::Size other_size{};      // ...this one
    int others = 0;                // other terminals showing this window
    std::uint32_t accent = 0xcba6f7, accent2 = 0xf5c2e7;
};
[[nodiscard]] Canvas bar(const BarView& v, int width);
/// What each of the window's tabs is called on the bar (`mode`: the tab_pill
/// setting) -- and so everywhere else, the map and find included.
[[nodiscard]] std::vector<std::string> tab_labels(const proto::WindowInfo& w, std::string_view mode);

// ── the panel ─────────────────────────────────────────────────────────────
enum class PanelMode : std::uint8_t { list, input_new, input_rename, confirm_close, keys, settings, search };
/// The map's shape (the stage above the list): the list itself, and all
/// that happens on its rows -- naming a new window, renaming, a close
/// question -- and find, which keeps it. Never re-laid out between them.
[[nodiscard]] constexpr bool map_shaped(PanelMode m) noexcept { return m != PanelMode::keys && m != PanelMode::settings; }
/// Rows the map lists for `items` windows/tabs/frames: the "＋ New window"
/// row (or its name field) too, but in find (its results instead).
[[nodiscard]] constexpr int map_rows(PanelMode m, int items) noexcept { return items + (m == PanelMode::search ? 0 : 1); }

/// One search result: a window, a tab, an action or a setting -- with what
/// clicking it (or ↵) does, so every kind runs through the same path.
struct Found {
    enum class Kind : std::uint8_t { window, tab, action, setting } kind = Kind::action;
    std::string title, detail;
    std::string about;                // longer, for the preview side (settings: what it does)
    std::string glyph;                // overrides the kind's glyph
    std::vector<std::uint16_t> hits;  // byte offsets in `title` that matched
    Target target;                    // what it does
    int item = -1;                    // windows and tabs: their panel row (for the preview)
    int score = 0;
};

/// One row of the ⚙ page.
/// A choice's target index: row * kChoiceStride + choice.
inline constexpr int kChoiceStride = 1024;
struct SettingRow {
    std::string section;  // its group's title (a header shows where it changes)
    int sec = 0;          // ...and its index in PanelView::sections
    std::string label, help;
    std::vector<std::string> choices;
    int picked = 0;       // 0 is the default
    std::vector<std::uint32_t> swatches;  // per choice, for colour options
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
    char prefix = 'a';
    std::int64_t now_ms = 0;
    std::uint32_t accent = 0xcba6f7, accent2 = 0xf5c2e7;
    const std::vector<SettingRow>* settings = nullptr;
    const std::vector<SettingSection>* sections = nullptr;
    std::string_view settings_path;
    std::string_view settings_problem;  // the file didn't parse, or named something zero doesn't know
    // the terminal's native scrollback: how the wheel works here
    const std::vector<Found>* found = nullptr;  // search mode: the results
    const proto::ScreenShot* here = nullptr;  // this terminal's own screen (until the server's previews arrive)
};
/// Where things go in a panel of `width` x `height`, at any width: wide,
/// the list on the left and a live preview beside it; narrow, the preview stacks with the list.
struct PanelLayout {
    int list_w = 0, list_rows = 0, list_y = 1;   // list: columns, rows, and first panel row
    int pv_x = 0, pv_y = 0, pv_w = 0, pv_h = 0;  // the screen preview (0 x 0: none)
    bool stacked = false;            // preview and list share a column
    bool preview_above = false;      // full-width live screen above the list
};
[[nodiscard]] PanelLayout panel_layout(int width, int height, int items, bool preview_above = false);
/// Rows the panel wants for this many list items, given the space.
[[nodiscard]] int panel_height(int items, int program_rows, int width, bool full_preview = false);
/// How many list rows a panel of `width` x `height` shows.
[[nodiscard]] int panel_list_rows(int height, int width = 0, int items = 0, bool preview_above = false);
[[nodiscard]] Canvas panel(const PanelView& v, int width, int height);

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
