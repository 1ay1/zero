// Fullscreen scrolling through a tab's history, and a tab's screen as it
// is (paint_screen: the panel's preview and the history's backdrop).

#include "view_common.hpp"

#include "zero/core/glyph.hpp"

namespace zero::ui {
using namespace detail;

namespace detail {

namespace {
/// What a run adds to a cell's look beyond bold, dim, italic and a plain underline.
void decorate(Style& st, const proto::Run& run) {
    st.underline_style = run.ul;
    st.underline_color = run.ul_color;
    st.strike = (run.attr & proto::run_strike) != 0;
    st.overline = (run.attr & proto::run_overline) != 0;
    st.underline = st.underline || run.ul != 0;
}
}  // namespace

/// A tab's screen as it is: row 0 at the top (cropped around the cursor
/// when it's taller than the screen), the terminal's default colours left as
/// its own, the cursor where the program has it.
void paint_screen(Canvas& cv, const proto::ScreenShot& shot, int W, int H) {
    constexpr std::uint32_t D = proto::kDefaultColor;
    for (int y = 0; y < H; ++y) cv.fill(0, y, W, Style{D, D});
    const int cols = shot.cols ? shot.cols : W;
    if (cols < W)  // the tab is narrower than this window: what's past its edge is nothing
        for (int y = 0; y < H; ++y) {
            cv.fill(cols, y, W - cols, Style{c::surface0, c::crust});
            cv.text(cols, y, "▏", Style{c::surface0, c::crust});
        }
    const int R = static_cast<int>(shot.rows.size());
    int top = 0;
    if (R > H) top = shot.cursor ? std::clamp(static_cast<int>(shot.cursor_row) - H * 2 / 3, 0, R - H) : R - H;
    int left = 0;
    if (cols > W && shot.cursor && shot.cursor_col >= W - 2) left = std::min(static_cast<int>(shot.cursor_col) - W * 2 / 3, cols - W);
    left = std::max(left, 0);
    for (int r = 0; r < std::min(H, R - top); ++r) {
        int col = 0;
        for (const auto& run : shot.rows[static_cast<std::size_t>(top + r)]) {
            std::uint32_t fg = run.fg, bg = run.bg;
            if (run.attr & proto::run_reverse) {
                std::swap(fg, bg);
                if (fg == D) fg = c::base;
                if (bg == D) bg = c::text;
            }
            if (run.attr & proto::run_dim) fg = blend(fg == D ? c::text : fg, bg == D ? c::base : bg, 0.45f);
            Style st{fg, bg, (run.attr & proto::run_bold) != 0, false, (run.attr & proto::run_italic) != 0,
                     (run.attr & proto::run_underline) != 0};
            decorate(st, run);
            for (std::size_t i = 0; i < run.text.size();) {
                const glyph::Glyph g = glyph::next(run.text, i);  // (a cluster: the cells the program's screen gave it)
                i += g.len;
                if (g.width == 0) {  // a mark: drawn on the glyph before it
                    if (col - left - 1 >= 0 && col - left <= std::min(W, cols)) {
                        cv.mark(col - left - 1, r, g.cp);
                        cv.mark(col - left - 1, r, g.marks);
                    }
                    continue;
                }
                const int cw = g.width;
                const int x = col - left;
                col += cw;
                if (x >= 0 && x + cw <= std::min(W, cols)) cv.put_glyph(x, r, g.cp, cw, g.marks, st);
            }
        }
    }
    if (shot.cursor) {
        const int cy = static_cast<int>(shot.cursor_row) - top, cx = static_cast<int>(shot.cursor_col) - left;
        if (cy >= 0 && cy < H && cx >= 0 && cx < W) {
            // (its colours only: what's under it keeps its cells -- a wide glyph both -- and its accents)
            cv.recolor(cx, cy, c::crust, acc);
            if (cv.wide_at(cx, cy)) cv.recolor(cx + 1, cy, c::crust, acc);
        }
    }
}

}  // namespace detail

Canvas history(const proto::HistoryView& hv, int width, int height, std::uint32_t accent, std::string_view query, bool typing,
               const std::function<void(Canvas&)>& mark, bool news) {
    constexpr std::uint32_t D = proto::kDefaultColor;
    Canvas cv(width, height, Style{D, D});
    for (int r = 0; r < std::min(height, static_cast<int>(hv.shot.rows.size())); ++r) {
        int col = 0;
        for (const auto& run : hv.shot.rows[static_cast<std::size_t>(r)]) {
            std::uint32_t fg = run.fg, bg = run.bg;
            if (run.attr & proto::run_reverse) {
                std::swap(fg, bg);
                if (fg == D) fg = c::base;  // (reverse of the defaults: something visible)
                if (bg == D) bg = c::text;
            }
            Style st{fg, bg, (run.attr & proto::run_bold) != 0, (run.attr & proto::run_dim) != 0,
                     (run.attr & proto::run_italic) != 0, (run.attr & proto::run_underline) != 0};
            decorate(st, run);
            for (std::size_t i = 0; i < run.text.size();) {
                const glyph::Glyph g = glyph::next(run.text, i);
                i += g.len;
                if (g.width == 0) {  // a mark: drawn on the glyph before it
                    if (col > 0 && col <= width) {
                        cv.mark(col - 1, r, g.cp);
                        cv.mark(col - 1, r, g.marks);
                    }
                    continue;
                }
                if (col + g.width <= width) cv.put_glyph(col, r, g.cp, g.width, g.marks, st);
                col += g.width;
            }
        }
    }
    // the search's matches: all of them lit, the one you're on brighter
    for (const auto& mk : hv.marks)
        for (int x = mk.col; x < std::min<int>(mk.col + mk.len, width); ++x)
            if (mk.row < height) cv.recolor(x, mk.row, c::crust, mk.current ? c::peach : c::yellow);
    if (mark) mark(cv);  // the selection, the link under the pointer

    // an overlay scrollbar, as a native one: just the thumb, on the last column
    if (hv.total > 0 && height >= 3 && width >= 10) {
        const int all = hv.total + height;
        const int size = std::clamp(height * height / all, 1, height);
        const int top = (hv.total - std::min(hv.offset, hv.total)) * (height - size) / std::max(1, hv.total);
        for (int y = top; y < top + size && y < height; ++y) cv.text(width - 1, y, "▐", Style{c::overlay1, c::surface0});
    }

    // the pill, top right: where you are, the search, how to get back
    // (of how many there are: the history's rows, all of them, not just those in view)
    const std::string all_rows = std::to_string(hv.total);
    std::string where = hv.offset ? " ↑ " + std::to_string(hv.offset) + " of " + all_rows + (hv.total == 1 ? " line up " : " lines up ")
                                  : " at the bottom · " + all_rows + (hv.total == 1 ? " line back " : " lines back ");
    std::string how = width >= 70 ? " type or click to return · / search " : " esc back ";
    std::string q;
    if (typing || !query.empty()) {
        q = " / " + std::string(query) + (typing ? "▏" : "") + " ";
        how = hv.missed ? " no more · n/N  esc back " : typing ? " ↵ find  esc back " : " n older  N newer  esc back ";
    }
    const std::string fresh = news ? " ● new output ↓ " : "";
    const int x = std::max(0, width - 1 - text_width(where) - text_width(q) - text_width(how) - text_width(fresh) - 1);
    int e = cv.text(x, 0, where, Style{c::crust, accent, true});
    if (!q.empty()) e = cv.text(e, 0, q, Style{hv.missed ? c::red : c::text, c::surface0, true});
    if (!fresh.empty()) e = cv.text(e, 0, fresh, Style{c::green, c::surface0, true});
    cv.text(e, 0, how, Style{c::subtext0, c::surface0});
    return cv;
}

Canvas history_frame(const proto::HistoryView& hv, const proto::ScreenShot& background, int width, int height, int x, int y,
                     int frame_width, int frame_height, std::uint32_t accent, std::string_view query, bool typing,
                     const std::function<void(Canvas&)>& mark, bool news) {
    acc = accent;
    acc2 = accent;
    constexpr std::uint32_t D = proto::kDefaultColor;
    Canvas cv(width, height, Style{D, D});
    paint_screen(cv, background, width, height);
    Canvas frame = history(hv, frame_width, frame_height, accent, query, typing, mark, news);
    cv.blit(frame, x, y);
    return cv;
}

}  // namespace zero::ui
