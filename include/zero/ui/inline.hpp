#pragma once
// zero's UI: the tab bar on the terminal's last row, and the panel that opens
// above it. Both are drawn into a Canvas -- cells plus a hit map -- so a mouse
// click resolves to exactly what was drawn under it.

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "zero/proto/protocol.hpp"

namespace zero::ui {

// ── what a cell does when clicked ─────────────────────────────────────────
enum class Hit : std::uint8_t {
    none,
    logo,        // the ⚡ zero pill: opens / closes the panel
    tab,         // index = session
    add,         // ＋ new session
    row,         // panel list row, index = session
    row_rename,  // the ✎ on a row
    row_close,   // the ✕ on a row
    new_row,     // "＋ New session" row
    btn_new, btn_rename, btn_detach, btn_keys, btn_close,
    confirm_yes, confirm_no,
    input,       // the text field
    list,        // background of the list (for the wheel)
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
    [[nodiscard]] Target hit(int x, int y) const;
    /// Bytes that draw the canvas with its top-left at screen row `row0`
    /// (0-based), column 0. Assumes origin mode off and a plain state.
    [[nodiscard]] std::string render(int row0) const;

private:
    struct Cell {
        char32_t cp = U' ';
        std::uint8_t width = 1;  // 0 = right half of a wide glyph
        Style st;
    };
    int w_ = 0, h_ = 0;
    std::vector<Cell> cells_;
    std::vector<Target> hits_;
};

/// Display width of UTF-8 text in cells.
[[nodiscard]] int text_width(std::string_view s);

// ── the bar ───────────────────────────────────────────────────────────────
struct BarView {
    const proto::Sessions* sessions = nullptr;
    std::string_view current;
    bool active = false;           // the panel is open: interactive styling
    Target hover;
    const std::map<std::string, std::int64_t>* seen = nullptr;  // session -> last active_ms seen
    char prefix = 'b';
    std::string_view clock;        // "14:32", empty for none
    std::string_view toast;        // a passing message, shown on the right
};
[[nodiscard]] Canvas bar(const BarView& v, int width);

// ── the panel ─────────────────────────────────────────────────────────────
enum class PanelMode : std::uint8_t { list, input_new, input_rename, confirm_close, keys };

struct PanelView {
    const proto::Sessions* sessions = nullptr;
    std::string_view current;
    int selected = 0;              // 0..n-1 sessions, n = the "new" row
    int scroll = 0;                // first list row shown
    Target hover;
    PanelMode mode = PanelMode::list;
    int target = -1;               // session being renamed / closed
    std::string_view input;        // the text field
    char prefix = 'b';
    std::int64_t now_ms = 0;
};
/// Rows the panel wants for this many sessions, given the program's rows.
[[nodiscard]] int panel_height(int sessions, int program_rows);
/// How many list rows a panel of `height` shows.
[[nodiscard]] int panel_list_rows(int height);
[[nodiscard]] Canvas panel(const PanelView& v, int width, int height);

}  // namespace zero::ui
