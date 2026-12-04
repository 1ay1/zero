#include <algorithm>
#include <charconv>
#include <cstring>

#include <toe/term/update.hpp>

#include "zero/term/snapshot.hpp"

namespace zero::term {

using toe::term::Attr;
using toe::term::Cell;
using toe::term::Color;
using toe::term::Pen;
using toe::term::Screen;

void append_utf8(std::string& out, char32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

namespace {

void num(std::string& out, long v) {
    char buf[24];
    auto [p, ec] = std::to_chars(buf, buf + sizeof buf, v);
    out.append(buf, p);
}

void cup(std::string& out, int row, int col) {  // 0-based in, 1-based out
    out += "\x1b[";
    num(out, row + 1);
    out.push_back(';');
    num(out, col + 1);
    out.push_back('H');
}

// SGR for a colour: `base` 30 (fg) / 40 (bg); `ext` 38 / 48 / 58.
void color(std::string& out, const Color& c, int base, int ext) {
    if (auto ix = c.as<toe::term::IndexedColor>()) {
        out.push_back(';');
        if (base && ix->index < 8) {
            num(out, base + ix->index);
        } else if (base && ix->index < 16) {
            num(out, base + 60 + (ix->index - 8));
        } else {
            num(out, ext);
            out += ";5;";
            num(out, ix->index);
        }
    } else if (auto tc = c.as<toe::term::TrueColor>()) {
        out.push_back(';');
        num(out, ext);
        out += ";2;";
        num(out, tc->rgb.r);
        out.push_back(';');
        num(out, tc->rgb.g);
        out.push_back(';');
        num(out, tc->rgb.b);
    }
}

void sgr(std::string& out, const Pen& p) {
    out += "\x1b[0";
    const Attr a = p.attr;
    using toe::term::has;
    if (has(a, Attr::Bold)) out += ";1";
    if (has(a, Attr::Faint)) out += ";2";
    if (has(a, Attr::Italic)) out += ";3";
    if (has(a, Attr::Underline)) {
        const auto u = static_cast<int>(p.underline);
        if (u <= 1) {
            out += ";4";
        } else {
            out += ";4:";
            num(out, u);
        }
    }
    if (has(a, Attr::Blink)) out += ";5";
    if (has(a, Attr::Reverse)) out += ";7";
    if (has(a, Attr::Hidden)) out += ";8";
    if (has(a, Attr::Strike)) out += ";9";
    if (has(a, Attr::Overline)) out += ";53";
    color(out, p.fg, 30, 38);
    color(out, p.bg, 40, 48);
    color(out, p.underline_color, 0, 58);
    out.push_back('m');
}

/// A cell that prints nothing a blank wouldn't: safe to trim at line end.
bool trimmable(const Cell& c) {
    return c.cp == U' ' && c.marks == 0 && c.pen.bg.index() == 0 &&
           !toe::term::has(c.pen.attr, Attr::Reverse | Attr::Underline | Attr::Strike | Attr::Overline);
}

class RowWriter {
public:
    RowWriter(std::string& out, const Screen& s) : out_{out}, s_{s} {}

    /// Print cells [0, limit) (trailing trimmable blanks dropped unless
    /// `keep_all`), never wider than `max_cols`. Returns columns printed.
    int write(std::span<const Cell> cells, int max_cols, bool keep_all) {
        std::size_t end = std::min<std::size_t>(cells.size(), static_cast<std::size_t>(max_cols));
        if (!keep_all)
            while (end > 0 && (trimmable(cells[end - 1]) || cells[end - 1].spacer())) --end;
        int col = 0;
        for (std::size_t i = 0; i < end; ++i) {
            const Cell& c = cells[i];
            if (c.spacer()) continue;
            const int w = c.width == 2 ? 2 : 1;
            if (col + w > max_cols) break;
            if (!(c.pen == pen_)) {
                sgr(out_, c.pen);
                pen_ = c.pen;
            }
            const char32_t cp = c.cp < 0x20 || c.cp == 0x7f ? U' ' : c.cp;
            append_utf8(out_, cp);
            for (char32_t m : s_.marks_of(c)) append_utf8(out_, m);
            col += w;
        }
        return col;
    }

    void plain() {
        if (!pen_.is_default()) {
            out_ += "\x1b[0m";
            pen_ = Pen{};
        }
    }

private:
    std::string& out_;
    const Screen& s_;
    Pen pen_{};
};

void modes(std::string& out, const toe::term::Model& m, std::string_view title_prefix) {
    const Screen& s = m.screen;
    out += s.cursor_shown() ? "\x1b[?25h" : "\x1b[?25l";
    const auto st = s.cursor_style();
    using Shape = Screen::CursorShape;
    if (st == Screen::CursorStyle{}) {
        out += "\x1b[0 q";  // the user's own default shape
    } else {
        const int base = st.shape == Shape::block ? 1 : st.shape == Shape::underline ? 3 : 5;
        out += "\x1b[";
        num(out, base + (st.blink ? 0 : 1));
        out += " q";
    }
    out += s.bracketed_paste() ? "\x1b[?2004h" : "\x1b[?2004l";
    out += s.app_cursor_keys() ? "\x1b[?1h" : "\x1b[?1l";
    out += s.app_keypad() ? "\x1b=" : "\x1b>";
    out += "\x1b[?9l\x1b[?1000l\x1b[?1002l\x1b[?1003l";
    switch (s.mouse_mode()) {
        case Screen::MouseMode::off: break;
        case Screen::MouseMode::x10: out += "\x1b[?9h"; break;
        case Screen::MouseMode::normal: out += "\x1b[?1000h"; break;
        case Screen::MouseMode::button: out += "\x1b[?1002h"; break;
        case Screen::MouseMode::any: out += "\x1b[?1003h"; break;
    }
    out += s.mouse_sgr() ? "\x1b[?1006h" : "\x1b[?1006l";
    out += s.report_focus(true).empty() ? "\x1b[?1004l" : "\x1b[?1004h";
    out += "\x1b[=";
    num(out, s.kitty_keyboard_flags());
    out += ";1u";
    if (const int mok = s.modify_other_keys(); mok) {
        out += "\x1b[>4;";
        num(out, mok);
        out += 'm';
    } else {
        out += "\x1b[>4m";  // (the terminal's own setting)
    }
    out += "\x1b]2;";
    out += title_prefix;
    out += m.title;
    out += "\x1b\\";
}

void paint_grid(std::string& out, const Screen& s, proto::Size size) {
    RowWriter w{out, s};
    const int rows = s.size().rows;
    for (int r = 0; r < size.rows; ++r) {
        cup(out, r, 0);
        int printed = 0;
        if (r < rows) printed = w.write(s.row(toe::Row{r}), size.cols, false);
        w.plain();
        if (printed < size.cols) out += "\x1b[K";
    }
}

void place_cursor(std::string& out, const Screen& s, proto::Size size) {
    const auto c = s.cursor();
    cup(out, std::min<int>(c.row.v, size.rows - 1), std::min<int>(c.col.v, size.cols - 1));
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
        if (opt.repaint) paint_grid(out, s, {static_cast<std::uint16_t>(cols), static_cast<std::uint16_t>(rows)});
        modes(out, m, opt.title_prefix);
        place_cursor(out, s, {static_cast<std::uint16_t>(cols), static_cast<std::uint16_t>(rows)});
        out += "\x1b[?2026l";
        return out;
    }

    out += "\x1b[?2026h\x1b[?1049l\x1b[r\x1b[0m\x1b[?7h";
    if (opt.clear_scrollback) {
        // (only on zero's own alternate screen: it has no scrollback, so the
        // screen is all there is -- ED 3 would empty YOUR terminal's history)
        out += "\x1b[H\x1b[2J";
    } else {
        out += "\r\n";  // leave the line the user launched us from intact
        if (!opt.divider.empty()) out += "\x1b[2m" + opt.divider + "\x1b[0m\x1b[K\r\n";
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
            while (first < live_top) {
                bool blank = true;
                for (const auto& c : s.abs_row_cells(first))
                    if (!c.blank()) {
                        blank = false;
                        break;
                    }
                if (!blank) break;
                ++first;
            }
        }
        const std::int64_t last = live_top + rows;  // exclusive
        RowWriter w{out, s};
        for (std::int64_t abs = first; abs < last; ++abs) {
            const bool wrapped = abs + 1 < last && s.wrapped_abs(abs);
            const int printed = w.write(s.abs_row_cells(abs), cols, wrapped);
            if (printed < cols) {
                w.plain();
                out += "\x1b[K";
            }
            if (abs + 1 < last && !(wrapped && printed == cols)) out += "\r\n";
        }
        w.plain();
    } else {
        // A full-screen program: its primary screen (and history) is parked
        // inside toe's swapped ring. Paint the alternate screen it shows.
        out += "\x1b[?1049h";
        paint_grid(out, s, {static_cast<std::uint16_t>(cols), static_cast<std::uint16_t>(rows)});
    }

    modes(out, m, opt.title_prefix);
    place_cursor(out, s, {static_cast<std::uint16_t>(cols), static_cast<std::uint16_t>(rows)});
    out += "\x1b[?2026l";
    return out;
}

std::string transcript(const toe::term::Model& m, int max_lines) {
    const Screen& s = m.screen;
    const int cols = s.size().cols;
    std::string out;
    const auto blank = [&](std::span<const Cell> row) {
        for (const Cell& c : row)
            if (!c.blank()) return false;
        return true;
    };
    RowWriter w{out, s};
    if (s.on_alt_screen()) {
        // a full-screen program: what it showed, as lines
        int last = s.size().rows - 1;
        while (last >= 0 && blank(s.row(toe::Row{last}))) --last;
        for (int r = std::max(0, last + 1 - max_lines); r <= last; ++r) {
            w.write(s.row(toe::Row{r}), cols, false);
            w.plain();
            out += "\r\n";
        }
    } else {
        std::int64_t last = s.viewport_to_abs(0) + s.size().rows - 1;
        while (last >= 0 && blank(s.abs_row_cells(last))) --last;
        const std::int64_t first = std::max<std::int64_t>(0, last + 1 - max_lines);
        for (std::int64_t abs = first; abs <= last; ++abs) {
            const bool wrapped = abs < last && s.wrapped_abs(abs);
            const int printed = w.write(s.abs_row_cells(abs), cols, wrapped);
            w.plain();
            if (!(wrapped && printed == cols)) out += "\r\n";
        }
    }
    w.plain();
    out += "\x1b[0m";
    return out;
}

std::string render_viewport(const toe::term::Model& m, proto::Size size) {
    std::string out;
    out.reserve(static_cast<std::size_t>(size.cols) * size.rows * 2 + 256);
    out += "\x1b[?2026h\x1b[?25l\x1b[0m";
    paint_grid(out, m.screen, size);
    place_cursor(out, m.screen, size);
    if (m.screen.cursor_shown()) out += "\x1b[?25h";
    out += "\x1b[?2026l";
    return out;
}

std::string paint_region(const toe::term::Model& m, int x, int y, int w, int h, std::vector<std::uint64_t>* seen) {
    const Screen& s = m.screen;
    std::string out;
    if (w <= 0 || h <= 0) return out;
    RowWriter wr{out, s};
    if (seen) seen->resize(static_cast<std::size_t>(h), 0);
    for (int r = 0; r < h; ++r) {
        const bool have = r < s.size().rows;
        if (seen && have) {
            const std::uint64_t v = s.row_version(r);
            if (v != 0 && (*seen)[static_cast<std::size_t>(r)] == v) continue;  // already there
            (*seen)[static_cast<std::size_t>(r)] = v;
        }
        cup(out, y + r, x);
        const int printed = have ? wr.write(s.row(toe::Row{r}), w, false) : 0;
        wr.plain();
        if (printed < w) {  // the rest of the pane's row, and nothing past it
            out += "\x1b[";
            num(out, w - printed);
            out += 'X';
        }
    }
    wr.plain();
    return out;
}

std::string pane_focus(const toe::term::Model& m, int x, int y, std::string_view title_prefix) {
    std::string out;
    modes(out, m, title_prefix);
    const auto c = m.screen.cursor();
    cup(out, y + std::min<int>(c.row.v, m.screen.size().rows - 1), x + std::min<int>(c.col.v, m.screen.size().cols - 1));
    return out;
}

std::string mouse_bytes(const toe::term::Model& m, int b, int x, int y, bool release) {
    using MM = Screen::MouseMode;
    const Screen& s = m.screen;
    const MM mode = s.mouse_mode();
    if (mode == MM::off) return {};
    const bool motion = b & 32, wheel = (b & 64) && !(b & 128);
    const bool held = (b & 3) != 3;
    if (motion && !wheel) {
        if (mode == MM::button && !held) return {};
        if (mode != MM::any && mode != MM::button) return {};
    }
    if (mode == MM::x10 && (release || wheel)) return {};
    // the legacy encodings put a coordinate in one byte (32 + n): past 223 it
    // can't be said, and xterm sends nothing (UTF-8 mode 1005 goes further)
    if (s.mouse_encoding() != 1005 && s.mouse_encoding() != 1006 && s.mouse_encoding() != 1015 && s.mouse_encoding() != 1016 &&
        (x > 223 || y > 223 || x < 1 || y < 1))
        return {};
    if (mode == MM::x10) b &= 3;
    std::string out;
    switch (s.mouse_encoding()) {
        case 1006:
        case 1016:
            out = "\x1b[<" + std::to_string(b) + ";" + std::to_string(x) + ";" + std::to_string(y) + (release ? "m" : "M");
            return out;
        case 1015:
            return "\x1b[" + std::to_string(32 + (release && !wheel ? (b & ~3) | 3 : b)) + ";" + std::to_string(x) + ";" + std::to_string(y) + "M";
        default: {
            out = "\x1b[M";
            out += static_cast<char>(32 + (release && !wheel ? (b & ~3) | 3 : b));
            for (int v : {x, y}) {
                v += 32;
                if (s.mouse_encoding() == 1005) append_utf8(out, static_cast<char32_t>(v));
                else out += static_cast<char>(std::min(v, 255));
            }
            return out;
        }
    }
}

std::string paint_rows(const toe::term::Model& m, int first, int last) {
    const Screen& s = m.screen;
    first = std::max(first, 0);
    last = std::min(last, s.size().rows - 1);
    std::string out;
    RowWriter w{out, s};
    for (int r = first; r <= last; ++r) {
        cup(out, r, 0);
        const int printed = w.write(s.row(toe::Row{r}), s.size().cols, false);
        w.plain();
        if (printed < s.size().cols) out += "\x1b[K";
    }
    w.plain();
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
}  // namespace

namespace {
/// paint_rows over `sel`'s rows, with `mark` applied to the cells inside it.
template <class Mark>
std::string paint_marked(const toe::term::Model& m, const Selection& sel, Mark mark) {
    const Screen& s = m.screen;
    const int cols = s.size().cols;
    std::string out;
    RowWriter w{out, s};
    for (int r = std::max(sel.r0, 0); r <= std::min(sel.r1, s.size().rows - 1); ++r) {
        // Rows are written whole so a highlight covers trailing blanks
        // inside the span too.
        std::vector<Cell> row(s.row(toe::Row{r}).begin(), s.row(toe::Row{r}).end());
        for (int c = 0; c < static_cast<int>(row.size()); ++c)
            if (selected(sel, r, c)) mark(row[static_cast<std::size_t>(c)].pen.attr);
        cup(out, r, 0);
        const int printed = w.write(row, cols, true);
        w.plain();
        if (printed < cols) out += "\x1b[K";
    }
    w.plain();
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

std::string sgr_for(const toe::term::Pen& p) {
    std::string out;
    sgr(out, p);
    return out;
}

std::string_view reset_modes() noexcept {
    // every mode a program can change what keys send with, back to the
    // terminal's own: cursor keys, keypad, kitty flags (every level), and
    // xterm's modifyOtherKeys -- left on, ⌃Q and friends arrive as escape codes
    return "\x1b[?2026l\x1b[0m\x1b[?1049l\x1b[?25h\x1b[0 q\x1b[?2004l\x1b[?1l\x1b>"
           "\x1b[?9l\x1b[?1000l\x1b[?1002l\x1b[?1003l\x1b[?1006l\x1b[?2029l\x1b[?1004l\x1b[<99u\x1b[=0;1u\x1b[>4m";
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
        if (runs.empty() || runs.back().fg != fg || runs.back().bg != bg || runs.back().attr != at || runs.back().link != link)
            runs.push_back({{}, fg, bg, at, std::string(link)});
        append_utf8(runs.back().text, cell.cp < 0x20 ? U' ' : cell.cp);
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
        append_utf8(t, row[c].cp < 0x20 ? U' ' : row[c].cp);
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

proto::ScreenShot history_shot(const toe::term::Model& m, int& offset, int rows, int max_cols, int& total) {
    const Screen& s = m.screen;
    proto::ScreenShot out;
    out.cols = static_cast<std::uint16_t>(s.size().cols);
    const std::int64_t live_top = s.on_alt_screen() ? 0 : s.viewport_to_abs(0);
    total = static_cast<int>(live_top);
    offset = std::clamp(offset, 0, total);
    const std::int64_t first = live_top - offset, end = live_top + s.size().rows;
    for (std::int64_t a = first; a < std::min<std::int64_t>(first + rows, end); ++a) {
        out.rows.push_back(runs_of(s, s.on_alt_screen() ? s.row(toe::Row{static_cast<int>(a)}) : s.abs_row_cells(a), max_cols));
        out.wrapped.push_back(!s.on_alt_screen() && s.wrapped_abs(a) ? 1 : 0);
    }
    return out;
}

// ── PassFilter ────────────────────────────────────────────────────────────

namespace {

constexpr std::size_t kMaxSeq = 16u << 20;

/// Length of the escape sequence at s[0] == ESC; 0 when it isn't complete yet.
std::size_t seq_length(std::string_view s) {
    if (s.size() < 2) return 0;
    const unsigned char k = static_cast<unsigned char>(s[1]);
    if (k == '[') {
        for (std::size_t i = 2; i < s.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            if (c >= 0x40 && c <= 0x7e) return i + 1;
            if (c < 0x20 || c > 0x7e) return i;  // malformed: pass what we have
            if (i > 512) return i;
        }
        return 0;
    }
    if (k == ']' || k == 'P' || k == '_' || k == '^' || k == 'X') {
        for (std::size_t i = 2; i < s.size(); ++i) {
            if (k == ']' && s[i] == '\a') return i + 1;
            if (s[i] == '\x1b') {
                if (i + 1 >= s.size()) return 0;
                if (s[i + 1] == '\\') return i + 2;
                return i;  // an ESC that isn't ST aborts the string
            }
        }
        return s.size() > kMaxSeq ? s.size() : 0;
    }
    if (k >= 0x20 && k <= 0x2f) {  // ESC intermediates final: ESC ( B, ESC # 8
        for (std::size_t i = 2; i < s.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            if (c >= 0x30 && c <= 0x7e) return i + 1;
            if (c < 0x20 || c > 0x7e) return i;
        }
        return 0;
    }
    return 2;
}

int first_param(std::string_view p) {
    int v = 0;
    std::from_chars(p.data(), p.data() + p.size(), v);
    return v;
}

bool csi_is_query(std::string_view seq) {
    std::string_view body = seq.substr(2);
    const char f = body.back();
    body.remove_suffix(1);
    std::size_t pe = 0;
    while (pe < body.size() && body[pe] >= 0x30 && body[pe] <= 0x3f) ++pe;
    const std::string_view P = body.substr(0, pe);
    const std::string_view I = body.substr(pe);
    switch (f) {
        case 'c': return I.empty();                                   // DA1/2/3
        case 'n': return I.empty() && !P.starts_with('>');            // DSR / CPR
        case 'p': return I == "$";                                    // DECRQM
        case 'q': return I.empty() && P.starts_with('>');             // XTVERSION
        case 'u': return I.empty() && P == "?";                       // kitty kbd query
        case 't': return I.empty() && first_param(P) <= 21;           // window ops/reports
        case 'm': return I.empty() && P.starts_with('?');             // XTQMODKEYS
        case 'S': return I.empty() && P.starts_with('?');             // XTSMGRAPHICS
        case 'x': return I.empty();                                   // DECREQTPARM
        case 'y': return I == "*";                                    // DECRQCRA
        default: return false;
    }
}

}  // namespace

bool PassFilter::emit_sequence(std::string_view seq, std::string& out) {
    const char k = seq[1];
    if (k == '[') {
        if (seq.size() >= 3 && seq.back() >= 0x40 && seq.back() <= 0x7e && csi_is_query(seq)) return true;
    } else if (k == ']') {
        // only a properly ended OSC is looked into (an aborted one -- ESC ]
        // then something else -- passes as is: the terminal sorts it out)
        std::string_view body = seq.substr(2);
        std::string_view term;
        if (body.ends_with('\a')) term = body.substr(body.size() - 1);
        else if (body.ends_with("\x1b\\")) term = body.substr(body.size() - 2);
        else {
            out.append(seq);
            return true;
        }
        body.remove_suffix(term.size());
        const auto semi = body.find(';');
        const int code = first_param(body.substr(0, semi));
        if ((code == 4 || (code >= 10 && code <= 19) || code == 52) && body.find('?') != body.npos) return true;
        if ((code == 0 || code == 2) && semi != body.npos && !prefix_.empty()) {
            out.append(seq.substr(0, 2 + semi + 1));
            out += prefix_;
            out.append(body.substr(semi + 1));
            out.append(term);
            return true;
        }
    } else if (k == 'P') {
        if (seq.starts_with("\x1bP$q") || seq.starts_with("\x1bP+q")) return true;  // DECRQSS, XTGETTCAP
    }
    // (kitty graphics, sixel: untouched -- your terminal shows the image, and
    // it's the one that can say whether it can: it answers, not the server)
    out.append(seq);
    return true;
}

void PassFilter::feed(std::string_view in, std::string& out) {
    // inside a long string sequence (OSC 52, an image): until a byte that
    // could end it arrives, just keep it -- rescanning would be quadratic
    if (pending_.size() > 64 && pending_[0] == '\x1b' && std::string_view("]P_^X").find(pending_[1]) != std::string_view::npos &&
        in.find_first_of("\x1b\a") == std::string_view::npos && pending_.size() + in.size() < kMaxSeq) {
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
        const std::size_t len = seq_length(data.substr(j));
        if (len == 0) {
            pending_.assign(data.substr(j));
            return;
        }
        emit_sequence(data.substr(j, len), out);
        i = j + len;
    }
}

}  // namespace zero::term
