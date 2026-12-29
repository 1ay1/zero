#include <algorithm>
#include <charconv>
#include <cstring>

#include <toe/input/keymap.hpp>  // the wheel as arrows: the bytes are toe's
#include <toe/term/pack.hpp>   // a save packs toe's own cells
#include <toe/term/paint.hpp>  // painting a toe screen is toe's; what to paint, and when, is zero's
#include <toe/term/update.hpp>
#include <toe/vt/sequence.hpp>

#include "zero/term/snapshot.hpp"

#include "zero/core/text.hpp"

namespace zero::term {

using toe::term::Attr;
using toe::term::Cell;
using toe::term::Color;
using toe::term::Pen;
using toe::term::Screen;
using toe::term::append_utf8;
using Painter = toe::term::Painter;

namespace {

/// The window title, with the window's name in front ("[work] vim").
void title(std::string& out, const toe::term::Model& m, std::string_view prefix) {
    out += "\x1b]2;";
    out += text::plain(prefix);
    out += text::plain(m.title);
    out += "\x1b\\";
}

/// The modes the program set, the title, the cursor: what a terminal needs
/// after its cells, to behave as the tab does.
void settle(std::string& out, const toe::term::Model& m, std::string_view title_prefix, int top = 0, int left = 0) {
    toe::term::paint_modes(out, m.screen);
    title(out, m, title_prefix);
    toe::term::place_cursor(out, m.screen, top, left);
}

}  // namespace

namespace {
/// The first history row to replay so that rows [first, live_top) come to
/// about `budget` bytes, the newest kept -- starting a logical line, not in
/// the middle of a wrapped one. Measured by painting each row (the newest
/// ones only: never more than the budget, and a little over).
std::int64_t within_budget(const Screen& s, std::int64_t first, std::int64_t live_top, std::size_t budget) {
    if (budget == 0 || first >= live_top) return first;
    std::size_t used = 0;
    std::string row;
    std::int64_t at = live_top;
    while (at > first) {
        row.clear();
        toe::term::paint_lines(row, s, at - 1, at);
        if (used + row.size() > budget) break;
        used += row.size();
        --at;
    }
    while (at < live_top && at > first && s.wrapped_abs(at - 1)) ++at;  // (a whole line, or none of it)
    return at;
}

/// "⋯ 8,120 earlier lines · ⌃A h": what the replay left out, and where it is.
void left_out(std::string& out, std::int64_t n) {
    if (n <= 0) return;
    std::string num = std::to_string(n);
    for (int k = static_cast<int>(num.size()) - 3; k > 0; k -= 3) num.insert(static_cast<std::size_t>(k), ",");
    out += "\x1b[0;2m⋯ " + num + (n == 1 ? " earlier line" : " earlier lines") + " of this tab are in zero's history · ⌃A h\x1b[0m\x1b[K\r\n";
}
}  // namespace

std::string render_full(const toe::term::Model& m, const SnapshotOptions& opt) {
    const Screen& s = m.screen;
    const int cols = s.size().cols;
    const int rows = s.size().rows;
    std::string out;
    out.reserve(static_cast<std::size_t>(cols) * 4 * (static_cast<std::size_t>(rows) + 256));

    if ((opt.in_place || opt.repaint) && !s.on_alt_screen()) {
        // The terminal shows this tab already. in_place: its cursor is where the
        // tab's is and the rows hold what they should (a fresh tab, started
        // under your prompt; above it, yours from before, untouched). repaint:
        // paint the rows where they are. Neither streams a line, so the
        // terminal's scrollback never gets a second copy.
        out += "\x1b[?2026h\x1b[0m";
        if (opt.repaint) toe::term::paint_rows(out, s, std::clamp(opt.repaint_from, 0, rows), rows - 1);
        settle(out, m, opt.title_prefix);
        out += "\x1b[?2026l";
        return out;
    }
    if (opt.repaint && s.on_alt_screen()) {
        // A full-screen program the terminal shows already (on its alternate
        // screen): its rows where they are; the terminal's own screen and
        // scrollback, under it, untouched.
        out += "\x1b[?2026h\x1b[0m\x1b[?1049h";
        toe::term::paint_rows(out, s, 0, rows - 1);
        const auto st = s.cursor_state();
        if (st.top != 0 || st.bottom != rows - 1) out += "\x1b[" + std::to_string(st.top + 1) + ";" + std::to_string(st.bottom + 1) + "r";
        settle(out, m, opt.title_prefix);
        out += "\x1b[?2026l";
        return out;
    }

    if (opt.resume && !s.on_alt_screen()) {
        // The terminal's screen holds the tab from row from_abs (left there
        // when it went fullscreen). Write from its top row over that, in
        // place: lines past the bottom scroll the region, into the
        // terminal's own scrollback -- each line of the tab there once. (Off
        // the alternate screen first: a terminal that mirrored a full-screen
        // program another one ran may still be on it.)
        const std::int64_t live_top = s.viewport_to_abs(0);
        out += "\x1b[?2026h\x1b[?1049l\x1b[r\x1b[0m\x1b[?7h\x1b[H";
        const std::int64_t from = std::clamp<std::int64_t>(opt.from_abs, 0, live_top);
        const std::int64_t first = within_budget(s, from, live_top, opt.max_bytes);
        left_out(out, first - from);
        toe::term::paint_lines(out, s, first, live_top + rows);
        settle(out, m, opt.title_prefix);
        out += "\x1b[?2026l";
        return out;
    }

    if (opt.clear_scrollback) {
        // (only on zero's own alternate screen: it has no scrollback, so the
        // screen is all there is -- ED 3 would empty YOUR terminal's history)
        out += "\x1b[?2026h\x1b[?1049l\x1b[r\x1b[0m\x1b[?7h\x1b[H\x1b[2J";
    } else {
        // What the screen shows -- your shell's lines, or the tab you leave --
        // stays yours: the cursor keeps its line (leaving the alternate screen
        // puts back a saved one, and the region's reset goes to the first row:
        // the lines under that would be written over, never reaching your
        // scrollback), and the tab starts on the next. All above scrolls up.
        out += "\x1b[?2026h\x1b" "7\x1b[?1049l\x1b[r\x1b" "8\x1b[0m\x1b[?7h\r\n";
        if (!opt.divider.empty()) out += opt.divider + "\x1b[0m\x1b[K\r\n";  // (styled by whoever made it)
    }

    if (!s.on_alt_screen()) {
        // Stream history + screen as ordinary lines. Everything above the
        // last `rows` lines scrolls into the terminal's own scrollback --
        // and so does whatever the terminal showed before: pushed up, kept.
        const std::int64_t live_top = s.viewport_to_abs(0);
        std::int64_t first = 0;
        if (opt.from_abs >= 0) {
            first = std::clamp<std::int64_t>(opt.from_abs, 0, live_top);
        } else {
            if (opt.history && live_top > static_cast<std::int64_t>(opt.history)) first = live_top - opt.history;
            // (a tab started mid-screen has blank rows above its first prompt: not worth replaying)
            while (first < live_top && std::ranges::all_of(s.abs_row_cells(first), [](const Cell& c) { return c.blank(); })) ++first;
        }
        // the newest of it, as much as a terminal takes in a moment
        const std::int64_t kept = within_budget(s, first, live_top, opt.max_bytes);
        left_out(out, kept - first);
        toe::term::paint_lines(out, s, kept, live_top + rows);
    } else {
        // A full-screen program: its primary screen (and history) is parked
        // inside toe's swapped ring. Paint the alternate screen it shows.
        out += "\x1b[?1049h";
        toe::term::paint_rows(out, s, 0, rows - 1);
    }

    settle(out, m, opt.title_prefix);
    out += "\x1b[?2026l";
    return out;
}

std::string transcript(const toe::term::Model& m, int max_lines) {
    const Screen& s = m.screen;
    const int cols = s.size().cols;
    std::string out;
    const auto blank = [](std::span<const Cell> row) { return std::ranges::all_of(row, [](const Cell& c) { return c.blank(); }); };
    Painter p{out, s};
    if (s.on_alt_screen()) {
        // a full-screen program: what it showed, as lines
        int last = s.size().rows - 1;
        while (last >= 0 && blank(s.row(toe::Row{last}))) --last;
        for (int r = std::max(0, last + 1 - max_lines); r <= last; ++r) {
            p.row(s.row(toe::Row{r}), cols);
            p.plain();
            out += "\r\n";
        }
    } else {
        std::int64_t last = s.viewport_to_abs(0) + s.size().rows - 1;
        while (last >= 0 && blank(s.abs_row_cells(last))) --last;
        const std::int64_t first = std::max<std::int64_t>(0, last + 1 - max_lines);
        for (std::int64_t abs = first; abs <= last; ++abs) {
            const bool wrapped = abs < last && s.wrapped_abs(abs);
            const int printed = p.row(s.abs_row_cells(abs), cols, wrapped ? Painter::Trim::none : Painter::Trim::trailing);
            p.plain();
            if (!(wrapped && printed == cols)) out += "\r\n";
        }
    }
    p.plain();
    out += "\x1b[0m";
    return out;
}

namespace {
/// One history row, packed (self-contained: its own pen and link).
std::string history_line(const Screen& s, std::int64_t abs) {
    std::string line;
    toe::term::pack_row(line, s, s.abs_row_cells(abs), s.wrapped_abs(abs));
    return line;
}
}  // namespace

bool TranscriptCache::update(const toe::term::Model& m, int max_lines, int budget) {
    const Screen& s = m.screen;
    if (s.on_alt_screen()) return true;  // (the alternate screen's rows only: painted whole, they're few)
    const auto hist = static_cast<std::int64_t>(s.viewport_to_abs(0));
    const auto want = static_cast<std::size_t>(std::min<std::int64_t>(hist, std::max(max_lines, 0)));
    if (s.history_rewrites() != rewrites || s.size().cols != cols) {  // rewritten (a resize, a clear): from scratch
        lines.clear();
        rewrites = s.history_rewrites();
        cols = s.size().cols;
        pushed = s.pushed_rows();
    }
    // what scrolled in since: the newest lines, at the back
    const auto delta = static_cast<std::int64_t>(s.pushed_rows() - pushed);
    pushed = s.pushed_rows();
    if (delta > 0) {
        if (delta >= static_cast<std::int64_t>(budget) || delta >= hist) {
            lines.clear();  // (more than a call paints: start again from the newest, the rest fills in after)
        } else {
            for (std::int64_t abs = hist - delta; abs < hist; ++abs) lines.push_back(history_line(s, abs));
            budget -= static_cast<int>(delta);
        }
    }
    while (lines.size() > want) lines.pop_front();
    // the run must end at the newest line: (re)start it there when empty
    while (lines.size() < want && budget-- > 0) {
        const std::int64_t abs = hist - 1 - static_cast<std::int64_t>(lines.size());
        if (abs < 0) break;
        lines.push_front(history_line(s, abs));
    }
    return lines.size() >= want;
}

std::size_t TranscriptCache::missing(const toe::term::Model& m, int max_lines) const {
    const Screen& s = m.screen;
    const auto hist = static_cast<std::size_t>(s.viewport_to_abs(0));
    const std::size_t want = std::min(hist, static_cast<std::size_t>(std::max(max_lines, 0)));
    if (s.history_rewrites() != rewrites || s.size().cols != cols) return want;
    const std::uint64_t delta = s.pushed_rows() - pushed;  // (new rows: the newest)
    if (delta >= want) return want;
    const std::size_t kept = std::min(lines.size(), want - static_cast<std::size_t>(delta));
    return want - kept;
}

std::string TranscriptCache::pack(const toe::term::Model& m, int max_lines) const {
    const Screen& s = m.screen;
    if (s.on_alt_screen()) return {};
    const auto hist = static_cast<std::size_t>(s.viewport_to_abs(0));
    const std::size_t n = std::min({lines.size(), hist, static_cast<std::size_t>(std::max(max_lines, 0))});
    std::size_t bytes = 64 + static_cast<std::size_t>(s.size().rows * s.size().cols);
    for (std::size_t k = lines.size() - n; k < lines.size(); ++k) bytes += lines[k].size();
    std::string out;
    out.reserve(bytes);
    toe::term::pack_begin(out, m, n);
    for (std::size_t k = lines.size() - n; k < lines.size(); ++k) out += lines[k];
    toe::term::pack_end(out, m);
    return out;
}

void below_output(toe::term::Model& m) {
    const Screen& s = m.screen;
    int last = s.size().rows - 1;
    const auto blank = [](std::span<const Cell> row) { return std::ranges::all_of(row, [](const Cell& c) { return c.blank(); }); };
    while (last >= 0 && blank(s.row(toe::Row{last}))) --last;
    if (last < 0) {
        (void)toe::term::feed_output(m, "\x1b[H");
        return;
    }
    (void)toe::term::feed_output(m, "\x1b[" + std::to_string(last + 1) + ";1H\r\n");
}

std::string rebuild(const toe::term::Model& m) {
    const Screen& s = m.screen;
    const int rows = s.size().rows;
    std::string out;
    if (!s.on_alt_screen()) {
        // history and screen as lines: they scroll into the new model's
        // history as they did into this one's
        toe::term::paint_lines(out, s, 0, s.viewport_to_abs(0) + rows);
    } else {
        // A full-screen program: first the screen it covers, with that
        // screen's history (as it'll be when the program leaves: a copy,
        // stepped off the alternate screen), then the program's own over it.
        toe::term::Model under = m;
        (void)toe::term::feed_output(under, "\x1b[?1049l");
        if (!under.screen.on_alt_screen()) out = rebuild(under);
        out += "\x1b[?1049h";
        toe::term::paint_rows(out, s, 0, rows - 1);
    }
    const auto st = s.cursor_state();
    if (st.top != 0 || st.bottom != rows - 1) {
        out += "\x1b[" + std::to_string(st.top + 1) + ";" + std::to_string(st.bottom + 1) + "r";
    }
    toe::term::paint_modes(out, s);
    toe::term::paint_cursor_state(out, s);
    if (!m.title.empty()) out += "\x1b]2;" + text::plain(m.title) + "\x1b\\";
    return out;
}

View view_with(View at, proto::Size size, proto::Size tab, int row, int col) {
    const int h = size.rows, w = size.cols;
    // up or down: no further than it has to (from above: what's over the cursor is what it's about)
    if (row < at.top || row >= at.top + h) at.top = row - (h - 1);
    // across: a quarter of the width past it, not a column a key; and home when it fits there again
    if (col >= at.left + w) at.left = col - w + 1 + w / 4;
    else if (col < w - w / 4) at.left = 0;
    else if (col < at.left) at.left = col - w / 4;
    return {std::clamp(at.top, 0, std::max(0, tab.rows - h)), std::clamp(at.left, 0, std::max(0, tab.cols - w))};
}

namespace {

/// Row `r` of the screen at the terminal's row `y`, from the screen's column `left` on: `w` columns.
void paint_row_from(std::string& out, const Screen& s, int r, int y, int left, int w) {
    out += "\x1b[" + std::to_string(y + 1) + ";1H\x1b[" + std::to_string(w) + 'X';
    if (r >= s.size().rows) return;
    auto cells = s.row(toe::Row{r});
    if (static_cast<std::size_t>(left) >= cells.size()) return;
    cells = cells.subspan(static_cast<std::size_t>(left));
    if (cells.front().spacer()) {  // (a wide glyph cut in two by the edge: a blank)
        out += "\x1b[C";
        cells = cells.subspan(1);
        --w;
    }
    Painter p{out, s};
    p.row(cells, w);
    p.plain();
}

}  // namespace

std::string render_viewport(const toe::term::Model& m, proto::Size size, View at, std::vector<std::uint64_t>* seen, bool shift, std::vector<Cell>* cells) {
    std::string out;
    if (!seen) out.reserve(static_cast<std::size_t>(size.cols) * size.rows * 2 + 256);
    out += "\x1b[?2026h\x1b[?25l\x1b[0m";
    if (at.left == 0) {
        out += paint_region(m, 0, 0, size.cols, size.rows, seen, at.top, shift, cells);
    } else {
        if (cells) cells->clear();
        std::vector<std::uint64_t> none;
        const std::uint64_t place = static_cast<std::uint64_t>(at.left) << 32 | static_cast<std::uint64_t>(at.top);  // (as paint_region's: another place, every row)
        auto& had = seen ? *seen : none;
        if (had.size() != static_cast<std::size_t>(size.rows) + 1 || had.back() != place) had.assign(static_cast<std::size_t>(size.rows) + 1, 0);
        had.back() = place;
        for (int y = 0; y < size.rows; ++y) {
            const std::uint64_t v = at.top + y < m.screen.size().rows ? m.screen.row_version(at.top + y) : ~0ull;
            if (v != 0 && std::exchange(had[static_cast<std::size_t>(y)], v) == v) continue;
            paint_row_from(out, m.screen, at.top + y, y, at.left, size.cols);
        }
    }
    const auto cur = m.screen.cursor();
    const int row = cur.row.v - at.top, col = cur.col.v - at.left;
    if (row >= 0 && row < size.rows && col >= 0 && col < size.cols) {
        toe::term::place_cursor(out, m.screen, -at.top, -at.left);
        if (m.screen.cursor_shown()) out += "\x1b[?25h";
    }
    out += "\x1b[?2026l";
    return out;
}

namespace {

/// How far up the rows a terminal has (`had`) went to be `now` (down:
/// negative), when shifting them saves drawing most of them again; else 0.
/// (toe's tokens name content: a row that scrolled keeps its own.)
int scrolled(const std::vector<std::uint64_t>& had, const std::vector<std::uint64_t>& now) {
    const int h = static_cast<int>(now.size());
    const auto same = [&](int by) {
        int n = 0;
        for (int i = std::max(0, -by); i < h && i + by < h; ++i) n += now[static_cast<std::size_t>(i)] != 0 && had[static_cast<std::size_t>(i + by)] == now[static_cast<std::size_t>(i)];
        return n;
    };
    const int in_place = same(0);
    if (h - in_place < 3) return 0;
    // where a few of its rows were before says how far they all went
    for (const int i : {0, h / 4, h / 2, 3 * h / 4, h - 1}) {
        const auto v = now[static_cast<std::size_t>(i)];
        if (v == 0 || had[static_cast<std::size_t>(i)] == v) continue;
        const auto at = std::find(had.begin(), had.begin() + h, v);
        if (at == had.begin() + h) continue;
        const int by = static_cast<int>(at - had.begin()) - i;
        if (same(by) >= in_place + 2) return by;
    }
    return 0;
}

/// The row at (x, y) shows `had`, and is to show `now`: only what differs, a
/// run at a time (a gap shorter than the bytes a move takes is written too).
void paint_changed(std::string& out, const Screen& s, std::span<const Cell> had, std::span<const Cell> now, int x, int y) {
    static constexpr Cell kBlank{};
    constexpr int kGap = 8;
    const int w = static_cast<int>(had.size());
    now = now.first(std::min(now.size(), had.size()));
    const auto old_at = [&](int i) -> const Cell& { return had[static_cast<std::size_t>(i)]; };
    const auto new_at = [&](int i) -> const Cell& { return i < static_cast<int>(now.size()) ? now[static_cast<std::size_t>(i)] : kBlank; };
    const auto same = [&](int i) {
        const Cell &a = old_at(i), &b = new_at(i);
        return a == b || (toe::term::trimmable(a) && toe::term::trimmable(b));
    };
    Painter p{out, s};
    for (int i = 0; i < w; ++i) {
        if (same(i)) continue;
        int a = i, b = i;
        for (int j = i + 1; j < w && j - b <= kGap; ++j)
            if (!same(j)) b = j;
        // (whole glyphs: half of a wide one is no cell of its own)
        while (a > 0 && (old_at(a).spacer() || new_at(a).spacer())) --a;
        while (b + 1 < w && (old_at(b + 1).spacer() || new_at(b + 1).spacer())) ++b;
        const int n = b - a + 1;
        toe::term::move_to(out, y, x + a);
        const int printed = a < static_cast<int>(now.size()) ? p.row(now.subspan(static_cast<std::size_t>(a), std::min(now.size() - static_cast<std::size_t>(a), static_cast<std::size_t>(n))), n) : 0;
        p.plain();
        if (printed < n) out += "\x1b[" + std::to_string(n - printed) + 'X';
        i = b;
    }
}

/// Clusters and links are numbers into a screen's own tables: not to be told apart by cell.
bool plain_cells(std::span<const Cell> row) {
    return std::ranges::all_of(row, [](const Cell& c) { return c.marks == 0 && c.link == 0; });
}

}  // namespace

std::string paint_region(const toe::term::Model& m, int x, int y, int w, int h, std::vector<std::uint64_t>* seen, int top, bool shift, std::vector<Cell>* cells) {
    const Screen& s = m.screen;
    std::string out;
    if (w <= 0 || h <= 0) return out;
    top = std::max(top, 0);
    if (!seen) {
        toe::term::paint_rows(out, s, top, top + h - 1, y - top, x, w);
        return out;
    }
    // only the rows the terminal doesn't have yet (a new offset: all of them)
    if (seen->size() != static_cast<std::size_t>(h) + 1 || seen->back() != static_cast<std::uint64_t>(top)) seen->assign(static_cast<std::size_t>(h) + 1, 0);
    seen->back() = static_cast<std::uint64_t>(top);
    const auto W = static_cast<std::size_t>(w);
    if (cells && cells->size() != W * static_cast<std::size_t>(h)) {
        cells->assign(W * static_cast<std::size_t>(h), Cell{});
        std::fill(seen->begin(), seen->end() - 1, 0);
    }
    if (shift && x == 0 && h > 2) {
        std::vector<std::uint64_t> now(static_cast<std::size_t>(h));
        for (int i = 0; i < h && top + i < s.size().rows; ++i) now[static_cast<std::size_t>(i)] = s.row_version(top + i);
        if (const int by = scrolled(*seen, now); by != 0) {
            const int n = std::abs(by);
            out += "\x1b[0m\x1b[" + std::to_string(y + 1) + ';' + std::to_string(y + h) + "r\x1b[" + std::to_string(y + 1) + ";1H\x1b[" + std::to_string(n) +
                   (by > 0 ? 'M' : 'L') + "\x1b[r";
            const auto b = seen->begin(), e = b + h;
            // (the rows that came are blank: ~0, as one past the screen's last)
            if (by > 0) std::fill(std::move(b + n, e, b), e, ~0ull);
            else std::fill(b, std::move_backward(b, e - n, e), ~0ull);
            if (cells) {
                const auto cb = cells->begin(), ce = cells->end();
                const auto by_cells = static_cast<std::ptrdiff_t>(W) * n;
                if (by > 0) std::fill(std::move(cb + by_cells, ce, cb), ce, Cell{});
                else std::fill(cb, std::move_backward(cb, ce - by_cells, ce), Cell{});
            }
        }
    }
    for (int i = 0; i < h; ++i) {
        const int r = top + i;
        const std::uint64_t v = r < s.size().rows ? s.row_version(r) : ~0ull;  // (past its last: blank, once)
        if (v != 0 && (*seen)[static_cast<std::size_t>(i)] == v) continue;  // already there
        const bool known = std::exchange((*seen)[static_cast<std::size_t>(i)], v) != 0;
        if (!cells) {
            toe::term::paint_rows(out, s, r, r, y - top, x, w);
            continue;
        }
        const std::span<Cell> had(cells->data() + W * static_cast<std::size_t>(i), W);
        std::span<const Cell> now;
        if (r < s.size().rows) now = s.row(toe::Row{r});
        now = now.first(std::min(now.size(), W));
        if (known && plain_cells(had) && plain_cells(now)) paint_changed(out, s, had, now, x, y + i);
        else toe::term::paint_rows(out, s, r, r, y - top, x, w);
        std::fill(std::ranges::copy(now, had.begin()).out, had.end(), Cell{});
    }
    return out;
}

std::string frame_modes(const toe::term::Model& m, std::string_view title_prefix) {
    std::string out;
    toe::term::paint_modes(out, m.screen);
    title(out, m, title_prefix);
    return out;
}

std::string frame_cursor(const toe::term::Model& m, int x, int y) {
    std::string out = m.screen.cursor_shown() ? "\x1b[?25h" : "";
    toe::term::place_cursor(out, m.screen, y, x);
    return out;
}

std::string wheel_keys(const toe::term::Model& m, bool down) {
    const toe::KeyEvent key{toe::SpecialKey{down ? toe::SpecialKey::Down : toe::SpecialKey::Up}, {}, toe::KeyEvent::Kind::press};
    const toe::KeyContext ctx{m.screen.app_cursor_keys(), 0};  // (plain arrows, whatever the kitty flags)
    toe::KeyBuf buf;
    const auto one = toe::encode_key(key, ctx, buf);
    std::string out;
    for (int k = 0; k < 3; ++k) out.append(one.data(), one.size());
    return out;
}

std::string paint_rows(const toe::term::Model& m, int first, int last) {
    std::string out;
    toe::term::paint_rows(out, m.screen, std::max(first, 0), std::min(last, m.screen.size().rows - 1));
    return out;
}

namespace {
bool selected(const Selection& s, int r, int c) {
    if (r < s.r0 || r > s.r1) return false;
    if (s.right >= 0 && (c < s.left || c > s.right)) return false;
    if (s.block) return c >= std::min(s.c0, s.c1) && c <= std::max(s.c0, s.c1);
    if (r == s.r0 && c < s.c0) return false;
    if (r == s.r1 && c > s.c1) return false;
    return true;
}

/// paint_rows over `sel`'s rows, with `mark` applied to the cells inside it.
template <class Mark>
std::string paint_marked(const toe::term::Model& m, const Selection& sel, Mark mark) {
    const Screen& s = m.screen;
    const int cols = s.size().cols;
    std::string out;
    Painter p{out, s};
    for (int r = std::max(sel.r0, 0); r <= std::min(sel.r1, s.size().rows - 1); ++r) {
        // Rows are written whole so a highlight covers trailing blanks
        // inside the span too.
        std::vector<Cell> row(s.row(toe::Row{r}).begin(), s.row(toe::Row{r}).end());
        for (int c = 0; c < static_cast<int>(row.size()); ++c)
            if (selected(sel, r, c)) mark(row[static_cast<std::size_t>(c)].pen.attr);
        toe::term::move_to(out, r, 0);
        const int printed = p.row(row, cols, Painter::Trim::none);
        p.plain();
        if (printed < cols) out += "\x1b[K";
    }
    p.plain();
    return out;
}
}  // namespace

std::string paint_selection(const toe::term::Model& m, const Selection& sel) {
    // each cell keeps its colours, reversed (as terminals draw their own selection)
    return paint_marked(m, sel, [](Attr& a) { a = a ^ Attr::Reverse; });
}

std::string paint_underline(const toe::term::Model& m, const Selection& sel) {
    return paint_marked(m, sel, [](Attr& a) { a = a | Attr::Underline; });
}

std::string selection_text(const toe::term::Model& m, const Selection& sel) {
    const Screen& s = m.screen;
    std::string out;
    for (int r = std::max(sel.r0, 0); r <= std::min(sel.r1, s.size().rows - 1); ++r) {
        const auto row = s.row(toe::Row{r});
        const int last = static_cast<int>(row.size()) - 1;
        const bool clip = sel.right >= 0;
        const int lo = clip ? std::max(sel.left, 0) : 0, hi = clip ? std::min(sel.right, last) : last;
        const int from = sel.block ? std::min(sel.c0, sel.c1) : r == sel.r0 ? sel.c0 : lo;
        const int to = sel.block ? std::min(std::max(sel.c0, sel.c1), hi) : r == sel.r1 ? std::min(sel.c1, hi) : hi;
        std::string line;
        for (int c = std::max(from, lo); c <= to; ++c) {
            const Cell& cell = row[static_cast<std::size_t>(c)];
            if (cell.spacer()) continue;
            append_utf8(line, cell.cp < 0x20 ? U' ' : cell.cp);
            for (char32_t mk : s.marks_of(cell)) append_utf8(line, mk);
        }
        const bool soft = !clip && !sel.block && r < sel.r1 && s.wrapped_abs(s.viewport_to_abs(r)) && to == last;
        if (!soft)
            while (!line.empty() && line.back() == ' ') line.pop_back();
        out += line;
        if (r < sel.r1 && !soft) out += '\n';
    }
    return out;
}

Selection word_at(const toe::term::Model& m, int r, int c) {
    const Screen& s = m.screen;
    Selection sel{r, c, r, c};
    if (r < 0 || r >= s.size().rows) return sel;
    const auto row = s.row(toe::Row{r});
    const int n = static_cast<int>(row.size());
    if (c < 0 || c >= n) return sel;
    const auto cls = [&](int i) {
        const char32_t cp = row[static_cast<std::size_t>(i)].cp;
        if (cp == U' ' || cp == 0) return 0;
        // word characters, plus what paths and URLs are made of
        if ((cp >= U'0' && cp <= U'9') || (cp >= U'a' && cp <= U'z') || (cp >= U'A' && cp <= U'Z') || cp > 0x7f ||
            std::u32string_view(U"_-./~:@%+=?&#").contains(cp))
            return 1;
        return 2 + static_cast<int>(cp);  // punctuation: each its own class
    };
    const int k = cls(c);
    while (sel.c0 > 0 && (cls(sel.c0 - 1) == k || row[static_cast<std::size_t>(sel.c0 - 1)].spacer())) --sel.c0;
    while (sel.c1 + 1 < n && (cls(sel.c1 + 1) == k || row[static_cast<std::size_t>(sel.c1 + 1)].spacer())) ++sel.c1;
    return sel;
}

std::vector<std::string> plain_tail(const toe::term::Model& m, int n, int max_cols) {
    const Screen& s = m.screen;
    std::vector<std::string> lines;
    for (int r = s.size().rows - 1; r >= 0 && static_cast<int>(lines.size()) < n; --r) {
        std::string line;
        int col = 0;
        for (const Cell& c : s.row(toe::Row{r})) {
            if (c.spacer()) continue;
            if (col >= max_cols) break;
            append_utf8(line, c.cp < 0x20 ? U' ' : c.cp);
            col += c.width == 2 ? 2 : 1;
        }
        while (!line.empty() && line.back() == ' ') line.pop_back();
        if (line.empty() && lines.empty()) continue;  // skip blank rows below the content
        lines.push_back(std::move(line));
    }
    std::reverse(lines.begin(), lines.end());
    return lines;
}

namespace {

std::uint32_t rgb_of(const Color& c) {
    if (auto t = c.as<toe::term::TrueColor>()) return (std::uint32_t{t->rgb.r} << 16) | (std::uint32_t{t->rgb.g} << 8) | t->rgb.b;
    if (auto ix = c.as<toe::term::IndexedColor>()) {
        // 0-15: Catppuccin Mocha's terminal colours (what zero's UI is drawn in)
        static constexpr std::uint32_t ansi[16] = {0x45475a, 0xf38ba8, 0xa6e3a1, 0xf9e2af, 0x89b4fa, 0xf5c2e7,
                                                   0x94e2d5, 0xbac2de, 0x585b70, 0xf38ba8, 0xa6e3a1, 0xf9e2af,
                                                   0x89b4fa, 0xf5c2e7, 0x94e2d5, 0xa6adc8};
        const int i = ix->index;
        if (i < 16) return ansi[i];
        if (i < 232) {
            static constexpr int lv[6] = {0, 95, 135, 175, 215, 255};
            const int k = i - 16;
            return (std::uint32_t(lv[k / 36]) << 16) | (std::uint32_t(lv[k / 6 % 6]) << 8) | std::uint32_t(lv[k % 6]);
        }
        const std::uint32_t g = static_cast<std::uint32_t>(8 + (i - 232) * 10);
        return (g << 16) | (g << 8) | g;
    }
    return proto::kDefaultColor;
}

std::uint8_t attr_of(const Pen& p) {
    std::uint8_t a = 0;
    if (has(p.attr, Attr::Bold)) a |= proto::run_bold;
    if (has(p.attr, Attr::Faint)) a |= proto::run_dim;
    if (has(p.attr, Attr::Italic)) a |= proto::run_italic;
    if (has(p.attr, Attr::Underline)) a |= proto::run_underline;
    if (has(p.attr, Attr::Strike)) a |= proto::run_strike;
    if (has(p.attr, Attr::Reverse)) a |= proto::run_reverse;
    if (has(p.attr, Attr::Overline)) a |= proto::run_overline;
    return a;
}

}  // namespace

/// One row as styled runs, trailing blanks dropped.
std::vector<proto::Run> runs_of(const Screen& s, std::span<const Cell> row, int max_cols) {
    int end = static_cast<int>(row.size());
    while (end > 0 && row[static_cast<std::size_t>(end - 1)].blank()) --end;
    end = std::min(end, max_cols);
    std::vector<proto::Run> runs;
    for (int c = 0; c < end; ++c) {
        const Cell& cell = row[static_cast<std::size_t>(c)];
        if (cell.spacer()) continue;
        const std::uint32_t fg = rgb_of(cell.pen.fg), bg = rgb_of(cell.pen.bg);
        const std::uint8_t at = attr_of(cell.pen);
        const std::string_view link = s.link_uri(cell.link);
        const bool under = has(cell.pen.attr, Attr::Underline);
        const std::uint8_t ul = under ? static_cast<std::uint8_t>(cell.pen.underline) : 0;
        const std::uint32_t ulc = under ? rgb_of(cell.pen.underline_color) : proto::kDefaultColor;
        if (runs.empty() || runs.back().fg != fg || runs.back().bg != bg || runs.back().attr != at || runs.back().link != link ||
            runs.back().ul != ul || runs.back().ul_color != ulc)
            runs.push_back({{}, fg, bg, at, std::string(link), ul, ulc});
        append_utf8(runs.back().text, cell.cp < 0x20 || (cell.cp >= 0x7f && cell.cp <= 0x9f) ? U' ' : cell.cp);
        for (char32_t mk : s.marks_of(cell)) append_utf8(runs.back().text, mk);
    }
    return runs;
}

proto::ScreenShot screen_shot(const toe::term::Model& m, int max_rows, int max_cols) {
    const Screen& s = m.screen;
    proto::ScreenShot out;
    out.cols = static_cast<std::uint16_t>(s.size().cols);
    const auto cur = s.cursor();
    out.cursor = s.cursor_shown();
    const int rows = s.size().rows;
    const auto blank_row = [&](int r) {
        for (const Cell& c : s.row(toe::Row{r}))
            if (!c.blank()) return false;
        return true;
    };
    // Rows that show something: drop blank rows below both the content and
    // the cursor (a shell's screen is mostly empty below its prompt).
    int last = rows - 1;
    while (last > cur.row.v && last > 0 && blank_row(last)) --last;
    int first = 0;
    if (last - first + 1 > max_rows) first = std::clamp(cur.row.v - max_rows * 2 / 3, 0, last - max_rows + 1);
    if (last - first + 1 > max_rows) last = first + max_rows - 1;
    out.cursor_row = static_cast<std::uint16_t>(std::max(0, cur.row.v - first));
    out.cursor_col = static_cast<std::uint16_t>(cur.col.v);
    if (cur.row.v < first || cur.row.v > last) out.cursor = false;

    for (int r = first; r <= last; ++r) out.rows.push_back(runs_of(s, s.row(toe::Row{r}), max_cols));
    return out;
}

namespace {
/// A row's text, and the column of each byte of it.
std::string row_text(const Screen& s, std::span<const Cell> row, std::vector<std::uint16_t>& col_of) {
    std::string t;
    col_of.clear();
    for (std::size_t c = 0; c < row.size(); ++c) {
        if (row[c].spacer()) continue;
        const std::size_t before = t.size();
        append_utf8(t, row[c].cp < 0x20 || (row[c].cp >= 0x7f && row[c].cp <= 0x9f) ? U' ' : row[c].cp);
        for (char32_t mk : s.marks_of(row[c])) append_utf8(t, mk);
        col_of.insert(col_of.end(), t.size() - before, static_cast<std::uint16_t>(c));
    }
    col_of.push_back(static_cast<std::uint16_t>(row.size()));
    return t;
}

/// Byte offsets of `needle` in `hay`; smart case.
std::vector<std::size_t> occurrences(std::string_view hay, std::string_view needle) {
    std::vector<std::size_t> out;
    if (needle.empty() || hay.size() < needle.size()) return out;
    const bool exact = std::ranges::any_of(needle, [](char ch) { return ch >= 'A' && ch <= 'Z'; });
    const auto low = [](char ch) { return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + 32) : ch; };
    for (std::size_t i = 0; i + needle.size() <= hay.size(); ++i) {
        if ((static_cast<unsigned char>(hay[i]) & 0xC0) == 0x80) continue;  // (inside a character)
        std::size_t k = 0;
        while (k < needle.size() && (exact ? hay[i + k] == needle[k] : low(hay[i + k]) == low(needle[k]))) ++k;
        if (k == needle.size()) out.push_back(i);
    }
    return out;
}

std::span<const Cell> abs_row(const Screen& s, std::int64_t a) {
    return s.on_alt_screen() ? s.row(toe::Row{static_cast<int>(a)}) : s.abs_row_cells(a);
}
}  // namespace

std::int64_t live_top(const toe::term::Model& m) { return m.screen.on_alt_screen() ? 0 : m.screen.viewport_to_abs(0); }

std::int64_t find_row(const toe::term::Model& m, std::string_view needle, std::int64_t from, int dir, bool inclusive, int& col) {
    const Screen& s = m.screen;
    const std::int64_t end = live_top(m) + s.size().rows;  // exclusive
    if (needle.empty() || end <= 0) return -1;
    std::int64_t a = from < 0 || from >= end ? end - 1 : from;
    if (!inclusive) a += dir > 0 ? -1 : 1;
    std::vector<std::uint16_t> cols;
    for (; a >= 0 && a < end; a += dir > 0 ? -1 : 1) {
        const std::string t = row_text(s, abs_row(s, a), cols);
        if (const auto hits = occurrences(t, needle); !hits.empty()) {
            col = cols[hits.front()];
            return a;
        }
    }
    return -1;
}

std::vector<proto::Mark> find_marks(const toe::term::Model& m, std::string_view needle, std::int64_t first, int n) {
    const Screen& s = m.screen;
    const std::int64_t end = live_top(m) + s.size().rows;
    std::vector<proto::Mark> out;
    std::vector<std::uint16_t> cols;
    for (std::int64_t a = std::max<std::int64_t>(first, 0); a < std::min(first + n, end); ++a) {
        const std::string t = row_text(s, abs_row(s, a), cols);
        for (const std::size_t h : occurrences(t, needle)) {
            const std::size_t last = std::min(h + needle.size(), cols.size() - 1);
            out.push_back({static_cast<std::uint16_t>(a - first), cols[h], static_cast<std::uint16_t>(std::max(1, cols[last] - cols[h])), false});
        }
    }
    return out;
}

std::int64_t history_base(const toe::term::Model& m, int rows) {
    return m.screen.on_alt_screen() ? 0 : live_top(m) + std::max(0, m.screen.size().rows - rows);
}

proto::ScreenShot history_shot(const toe::term::Model& m, int& offset, int rows, int max_cols, int& total) {
    const Screen& s = m.screen;
    proto::ScreenShot out;
    out.cols = static_cast<std::uint16_t>(s.size().cols);
    const std::int64_t base = history_base(m, rows);
    total = static_cast<int>(base);
    offset = std::clamp(offset, 0, total);
    const std::int64_t first = base - offset, end = live_top(m) + s.size().rows;
    for (std::int64_t a = first; a < std::min<std::int64_t>(first + rows, end); ++a) {
        out.rows.push_back(runs_of(s, s.on_alt_screen() ? s.row(toe::Row{static_cast<int>(a)}) : s.abs_row_cells(a), max_cols));
        out.wrapped.push_back(!s.on_alt_screen() && s.wrapped_abs(a) ? 1 : 0);
    }
    return out;
}

SaidText said_text(const toe::term::Model& m, std::int64_t first, int rows) {
    const Screen& s = m.screen;
    const std::int64_t end = live_top(m) + s.size().rows;
    SaidText out;
    for (std::int64_t a = std::max<std::int64_t>(first, 0); a < std::min(first + rows, end); ++a) {
        out.rows.push_back(static_cast<std::uint32_t>(out.text.size()));
        const auto row = abs_row(s, a);
        // (room for the row as ASCII, filled in place: a whole history goes through here)
        std::size_t n = out.text.size();
        out.text.resize(n + row.size());
        for (const Cell& c : row) {
            const char32_t p = c.cp;
            if (p < 0x80) {
                out.text[n] = static_cast<char>(p);
                n += (p >= '0' && p <= '9') || ((p | 0x20) >= 'a' && (p | 0x20) <= 'z');
            } else if (!c.spacer() && p >= 0xc0 && !(p >= 0x2000 && p < 0x2c00) && !(p >= 0xe000 && p < 0xf900) && p < 0x1f000) {  // (no borders, spinners, icons)
                const std::size_t left = out.text.size() - n;
                std::string wide;
                append_utf8(wide, p);
                out.text.replace(n, 1, wide);
                n += wide.size();
                out.text.resize(n + left - 1);
            }
        }
        out.text.resize(n);
    }
    return out;
}

std::int64_t find_said(const toe::term::Model& m, const SaidText& said, std::int64_t about) {
    constexpr std::size_t kKey = 64, kLeast = 12;
    constexpr std::int64_t kNear = 400;
    const std::int64_t end = live_top(m) + m.screen.size().rows;
    const auto look = [&](std::int64_t first, std::int64_t last, std::initializer_list<std::size_t> lens) -> std::int64_t {
        first = std::max<std::int64_t>(first, 0);
        const SaidText all = said_text(m, first, static_cast<int>(std::min(last, end) - first));
        // its first row's text -- or, that one gone (a line that counts, a
        // spinner), the next's: long pieces first, a short one may be anywhere
        for (const std::size_t len : lens)
            for (std::size_t k = 0; k < said.rows.size(); ++k) {
                if (k > 0 && said.rows[k] == said.rows[k - 1]) continue;  // (nothing on the row before)
                const std::string_view key = std::string_view(said.text).substr(said.rows[k], len);
                if (key.size() < len) break;
                std::int64_t best = -1;
                for (std::size_t at = all.text.find(key); at != std::string::npos; at = all.text.find(key, at + 1)) {
                    const std::int64_t row = first + (std::ranges::upper_bound(all.rows, static_cast<std::uint32_t>(at)) - all.rows.begin()) - 1;
                    const std::int64_t top = std::max<std::int64_t>(0, row - static_cast<std::int64_t>(k));
                    if (best < 0 || std::abs(top - about) < std::abs(best - about)) best = top;
                }
                if (best >= 0) return best;
            }
        return -1;
    };
    // (about where it was, most often: a tenth of the work)
    if (const std::int64_t at = look(about - kNear, about + kNear, {kKey}); at >= 0) return at;
    return look(0, end, {kKey, kKey / 2, kLeast});
}

// ── PassFilter ────────────────────────────────────────────────────────────
// Where sequences end and which are questions are toe's (toe/vt/sequence.hpp);
// what zero does with them -- drop the questions, name the window -- is here.

bool PassFilter::emit_sequence(std::string_view seq, std::string& out) {
    // the server's emulator answers questions; N terminals answering too would
    // put N replies in the program's input
    if (toe::vt::is_query(seq)) return true;
    // the clipboard (OSC 52, OSC 5522): asked and answered through the server,
    // with the terminal in use -- not every terminal on the tab at once
    if (seq.size() > 1 && seq[1] == ']') {
        const int osc = toe::vt::param(seq.substr(2, seq.find_first_of(";\a\x1b", 2) - 2), 0, -1);
        if (osc == 52 || osc == 5522) return true;
    }
    if (seq.size() > 1 && seq[1] == ']' && !prefix_.empty()) {
        // a window title gets the window's name in front: the window says where you are
        std::string_view body = seq.substr(2);
        std::string_view end;
        if (body.ends_with('\a')) end = body.substr(body.size() - 1);
        else if (body.ends_with("\x1b\\")) end = body.substr(body.size() - 2);
        body.remove_suffix(end.size());
        const auto semi = body.find(';');
        const int code = toe::vt::param(body.substr(0, semi), 0, -1);
        if (!end.empty() && (code == 0 || code == 2) && semi != body.npos) {
            out.append(seq.substr(0, 2 + semi + 1));
            out += prefix_;
            out.append(body.substr(semi + 1));
            out.append(end);
            return true;
        }
    }
    // (kitty graphics, sixel: untouched -- your terminal shows the image, and
    // it's the one that can say whether it can: it answers, not the server)
    out.append(seq);
    return true;
}

void PassFilter::feed(std::string_view in, std::string& out) {
    // inside a long string sequence (OSC 52, an image): until a byte that
    // could end it arrives, just keep it -- rescanning would be quadratic
    // (not when what's kept ends in ESC: that may be half of ST, and this
    // chunk's first byte decides -- kept unread, the finished string and all
    // the plain output after it waited for the next escape; CAN, SUB and the
    // 8-bit ST end a string too)
    if (pending_.size() > 64 && pending_[0] == '\x1b' && toe::vt::opens_string(pending_[1]) && pending_.back() != '\x1b' &&
        in.find_first_of("\x1b\a\x18\x1a\x9c") == std::string_view::npos && pending_.size() + in.size() < toe::vt::kMaxString) {
        pending_.append(in);
        return;
    }
    std::string joined;
    std::string_view data = in;
    if (!pending_.empty()) {
        joined = std::move(pending_);
        pending_.clear();
        joined.append(in);
        data = joined;
    }
    out.reserve(out.size() + data.size());
    std::size_t i = 0;
    while (i < data.size()) {
        const void* hit = std::memchr(data.data() + i, 0x1b, data.size() - i);
        const std::size_t j = hit ? static_cast<std::size_t>(static_cast<const char*>(hit) - data.data()) : data.size();
        out.append(data.substr(i, j - i));
        if (j == data.size()) break;
        const std::size_t len = toe::vt::sequence_length(data.substr(j));
        if (len == 0) {
            pending_.assign(data.substr(j));
            return;
        }
        emit_sequence(data.substr(j, len), out);
        i = j + len;
    }
}

std::int64_t screen_top(const toe::term::Model& m) { return m.screen.viewport_to_abs(0); }

int rows_moved_by_resize(const toe::term::Model& m, std::int64_t old_top) {
    const std::int64_t was = m.screen.remap_abs_after_resize(old_top);
    if (was < 0) return 0;  // (it fell out of a full history: nothing to tell)
    return static_cast<int>(std::clamp<std::int64_t>(m.screen.viewport_to_abs(0) - was, -4096, 4096));
}

}  // namespace zero::term
