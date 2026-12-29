// Snapshot fidelity, checked by toe itself: fold bytes into terminal A,
// render A as a resync stream, fold THAT into a fresh terminal B, and demand
// B's screen and history equal A's, cell for cell.

#include <chrono>
#include <random>

#include <toe/term/pack.hpp>
#include <toe/term/paint.hpp>
#include <toe/term/update.hpp>

#include "zero/term/snapshot.hpp"
#include "zt.hpp"

using namespace zero;
using toe::term::Model;

namespace {
Model make(int cols, int rows) {
    toe::term::Config cfg;
    cfg.scrollback_lines = 5000;
    return Model{cfg, toe::Extent{cols, rows}};
}

void feed(Model& m, std::string_view s) { (void)toe::term::feed_output(m, s); }

std::string row_text(const Model& m, std::int64_t abs) {
    std::string out;
    for (const auto& c : m.screen.abs_row_cells(abs)) {
        if (c.spacer()) continue;
        toe::term::append_utf8(out, c.cp);
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

bool same_cells(const Model& a, std::int64_t ra, const Model& b, std::int64_t rb) {
    auto x = a.screen.abs_row_cells(ra);
    auto y = b.screen.abs_row_cells(rb);
    const std::size_t n = std::max(x.size(), y.size());
    for (std::size_t i = 0; i < n; ++i) {
        const toe::term::Cell blank{};
        const auto& cx = i < x.size() ? x[i] : blank;
        const auto& cy = i < y.size() ? y[i] : blank;
        if (cx.cp != cy.cp || !(cx.pen == cy.pen) || cx.width != cy.width) return false;
    }
    return true;
}

/// B ends with A's screen at its bottom and A's history directly above.
void check_mirror(const Model& a, const Model& b) {
    const auto ta = a.screen.viewport_to_abs(0);
    const auto tb = b.screen.viewport_to_abs(0);
    for (int r = 0; r < a.screen.size().rows; ++r) {
        if (!same_cells(a, ta + r, b, tb + r)) {
            ::zt::check(false, "screen row " + std::to_string(r) + ": '" + row_text(a, ta + r) + "' vs '" +
                                   row_text(b, tb + r) + "'");
        }
    }
    CHECK(a.screen.cursor() == b.screen.cursor());
    for (std::int64_t k = 1; k <= ta; ++k) {
        if (tb - k < 0) break;
        if (row_text(a, ta - k) != row_text(b, tb - k)) {
            ::zt::check(false, "history -" + std::to_string(k) + ": '" + row_text(a, ta - k) + "' vs '" +
                                   row_text(b, tb - k) + "'");
            break;
        }
        CHECK(a.screen.wrapped_abs(ta - k) == b.screen.wrapped_abs(tb - k));
    }
}
}  // namespace

TEST("snapshot: plain history + screen rebuilds exactly") {
    Model a = make(40, 10);
    for (int i = 0; i < 100; ++i) feed(a, "line " + std::to_string(i) + "\r\n");
    feed(a, "$ prompt");
    Model b = make(40, 10);
    feed(b, term::render_full(a, {}));
    check_mirror(a, b);
    CHECK(b.screen.history_rows() >= 90);
}

TEST("snapshot: colours, attrs, wide chars, combining marks") {
    Model a = make(30, 6);
    feed(a, "\x1b[1;31mred\x1b[0m \x1b[38;2;10;20;30;48;5;200mtc\x1b[0m \x1b[3;4:3;58;2;1;2;3mcurly\x1b[0m\r\n");
    feed(a, "wide: 你好世界 e\xcc\x81 🎉\r\n");
    feed(a, "\x1b[7m reverse \x1b[0m\x1b[44m   \x1b[0m\r\n");
    Model b = make(30, 6);
    feed(b, term::render_full(a, {}));
    check_mirror(a, b);
}

TEST("snapshot: a preview keeps curly underline, its colour, strike and overline") {
    Model a = make(30, 3);
    feed(a, "\x1b[4:3;58;2;1;2;3mcurly\x1b[0m \x1b[53mover\x1b[0m \x1b[9mgone\x1b[0m \x1b[4mplain\x1b[0m");
    const auto shot = term::screen_shot(a, 3, 30);
    bool curly = false, over = false, strike = false, plain = false;
    for (const auto& run : shot.rows.at(0)) {
        if (run.ul == 3 && run.ul_color == 0x010203 && run.text == "curly") curly = true;
        if ((run.attr & proto::run_overline) && run.text == "over") over = true;
        if ((run.attr & proto::run_strike) && run.text == "gone") strike = true;
        if (run.ul == 1 && run.ul_color == proto::kDefaultColor && run.text == "plain") plain = true;
    }
    CHECK(curly && over && strike && plain);
}

TEST("snapshot: grapheme clusters (ZWJ, flags, skin tones, keycaps, VS16) survive a resync") {
    Model a = make(30, 6);
    feed(a, "fam: \xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7 |\r\n");  // man+ZWJ+woman+ZWJ+girl
    feed(a, "flag: \xf0\x9f\x87\xa9\xf0\x9f\x87\xaa \xf0\x9f\x87\xaf\xf0\x9f\x87\xb5 |\r\n");  // DE JP
    feed(a, "tone: \xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd | key: 1\xef\xb8\x8f\xe2\x83\xa3 | \xe2\x9d\xa4\xef\xb8\x8f |\r\n");
    feed(a, "hangul: \xe1\x84\x92\xe1\x85\xa1\xe1\x86\xab \xe0\xa4\x95\xe0\xa5\x8d\xe0\xa4\xb7 |\r\n");
    Model b = make(30, 6);
    feed(b, term::render_full(a, {}));
    check_mirror(a, b);
    // (check_mirror compares each cell's base glyph; the cluster's other code points are the cell's marks)
    const auto full = [](const Model& m, std::int64_t abs) {
        std::string out;
        for (const auto& c : m.screen.abs_row_cells(abs)) {
            if (c.spacer()) continue;
            toe::term::append_utf8(out, c.cp);
            for (char32_t mk : m.screen.marks_of(c)) toe::term::append_utf8(out, mk);
        }
        return out;
    };
    for (int r = 0; r < 4; ++r) {
        const std::string x = full(a, a.screen.viewport_to_abs(0) + r), y = full(b, b.screen.viewport_to_abs(0) + r);
        if (x != y) ::zt::check(false, "row " + std::to_string(r) + " lost part of a cluster: '" + x + "' vs '" + y + "'");
    }
    CHECK(full(b, b.screen.viewport_to_abs(0)).find("\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7") != std::string::npos);
}

TEST("snapshot: soft wraps survive (terminal can reflow them)") {
    Model a = make(20, 5);
    feed(a, std::string(55, 'x') + "\r\nshort\r\n" + std::string(20, 'y') + "z\r\n");
    for (int i = 0; i < 8; ++i) feed(a, "pad\r\n");
    Model b = make(20, 5);
    feed(b, term::render_full(a, {}));
    check_mirror(a, b);
}

TEST("snapshot: switch clears, alt screen repaints, modes restored") {
    Model a = make(30, 8);
    feed(a, "hist\r\n\x1b[?1049h\x1b[2J\x1b[3;5Hvim-ish\x1b[?2004h\x1b[?1h\x1b[?1002h\x1b[?1006h\x1b[6 q");
    Model b = make(30, 8);
    feed(b, "junk that must vanish\r\n");
    feed(b, term::render_full(a, {.clear_scrollback = true}));
    CHECK(b.screen.on_alt_screen());
    CHECK(b.screen.bracketed_paste());
    CHECK(b.screen.app_cursor_keys());
    CHECK(b.screen.mouse_mode() == toe::term::Screen::MouseMode::button);
    CHECK(b.screen.mouse_sgr());
    CHECK(b.screen.cursor_style().shape == toe::term::Screen::CursorShape::bar);
    CHECK(row_text(b, b.screen.viewport_to_abs(2)) == "    vim-ish");
    CHECK(a.screen.cursor() == b.screen.cursor());
}

TEST("snapshot: viewport repaint never scrolls") {
    Model a = make(20, 4);
    feed(a, "one\r\ntwo\r\nthree\r\nfour");
    Model b = make(20, 4);
    feed(b, "keep\r\n");
    const auto hist0 = b.screen.history_rows();
    feed(b, term::render_viewport(a, {20, 4}));
    CHECK(b.screen.history_rows() == hist0);
    CHECK(row_text(b, b.screen.viewport_to_abs(3)) == "four");
}

TEST("frames: rows that scrolled are shifted on the terminal: the same picture, for less, the rest of it untouched") {
    constexpr int W = 60, H = 14, Y = 5;  // a frame as wide as the terminal, rows over and under it
    Model a = make(W, H), b = make(W, H + 2 * Y);
    feed(b, "\x1b[?1049h");
    for (int r = 0; r < H + 2 * Y; ++r) feed(b, "\x1b[" + std::to_string(r + 1) + ";1Hkeep" + std::to_string(r));
    std::mt19937 rng(11);
    const auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
    std::vector<std::uint64_t> seen;
    feed(b, term::paint_region(a, 0, Y, W, H, &seen, 0, true));
    std::size_t line = 0, lines = 0;
    const auto same = [&] {
        bool ok = true;
        for (int r = 0; r < H; ++r) ok = ok && same_cells(a, a.screen.viewport_to_abs(r), b, b.screen.viewport_to_abs(Y + r));
        for (int r = 0; r < H + 2 * Y; ++r)
            if (r < Y || r >= Y + H) ok = ok && row_text(b, b.screen.viewport_to_abs(r)) == "keep" + std::to_string(r);
        return ok;
    };
    bool ok = true;
    for (int k = 0; k < 600; ++k) {
        const int what = pick(8);
        if (what < 4) {
            for (int n = 1 + pick(3); n > 0; --n) feed(a, "\r\n\x1b[3" + std::to_string(pick(8)) + "mline " + std::to_string(k) + " of a log, some words on it 漢");
        } else if (what == 4) {
            feed(a, "\x1b[" + std::to_string(1 + pick(H)) + ';' + std::to_string(1 + pick(W)) + "H\x1b[4" + std::to_string(pick(8)) + "mx\x1b[K\x1b[m");
        } else if (what == 5) {
            feed(a, "\x1b[3;9r\x1b[3;1H" + std::string(pick(2) ? "\x1b[2M" : "\x1b[2L") + "\x1b[r\x1b[" + std::to_string(H) + ";1H");
        } else if (what == 6) {
            feed(a, "\x1b[2J");
        } else {
            feed(a, "\x1b[H\x1bM\x1bMtop\x1b[" + std::to_string(H) + ";1H");
        }
        const std::string out = term::paint_region(a, 0, Y, W, H, &seen, 0, true);
        feed(b, out);
        ok = ok && same();
        if (what < 4) line += out.size(), ++lines;
    }
    CHECK(ok);
    std::printf("    a few lines of output in a frame of %d rows: %zu bytes\n", H, line / std::max<std::size_t>(lines, 1));
    CHECK(line / std::max<std::size_t>(lines, 1) < 500);
}

TEST("frames: only the cells that changed are sent, and the picture is the same as if all were") {
    for (const bool beside : {true, false}) {  // a frame with others on every side; one as wide as the terminal, that shifts
        constexpr int W = 50, H = 12, Y = 3;
        const int X = beside ? 9 : 0, BW = beside ? W + 2 * X : W, BH = H + 2 * Y;
        Model a = make(W, H), b = make(BW, BH);
        feed(b, "\x1b[?1049h");
        for (int r = 0; r < BH; ++r) feed(b, "\x1b[" + std::to_string(r + 1) + ";1H" + std::string(static_cast<std::size_t>(BW), '#'));
        std::mt19937 rng(23);
        const auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
        static const char* const kText[] = {"line of a log", "漢字かな", "a漢b字c", "e\u0301a\u0308", "\x1b]8;;http://x.y/\x1b\\link\x1b]8;;\x1b\\", "\x1b[7m rev \x1b[m", "\x1b[44m   \x1b[m", "👨‍👩‍👧 z", "      ", "\x1b[4mul\x1b[m"};
        std::vector<std::uint64_t> seen;
        std::vector<toe::term::Cell> cells;
        std::size_t sent = 0, whole = 0;
        bool ok = true;
        int size_h = H;
        for (int k = 0; k < 1500 && ok; ++k) {
            const int what = pick(10);
            if (what < 3) feed(a, "\r\nline " + std::to_string(k) + " " + kText[pick(10)] + " end");
            else if (what < 7) feed(a, "\x1b[" + std::to_string(1 + pick(H)) + ';' + std::to_string(1 + pick(W)) + "H" + kText[pick(10)]);
            else if (what == 7) feed(a, "\x1b[" + std::to_string(1 + pick(H)) + ';' + std::to_string(1 + pick(W)) + "H\x1b[4" + std::to_string(pick(8)) + "m\x1b[" + std::to_string(pick(3)) + "K\x1b[m");
            else if (what == 8) feed(a, pick(2) ? "\x1b[H\x1bM" : "\x1b[2;8r\x1b[2;1H\x1b[M\x1b[r");
            else if (pick(4) == 0) feed(a, pick(2) ? "\x1b[2J" : "\x1b" "c");
            if (k % 100 == 99) size_h = size_h == H ? H - 4 : H;  // (the frame is shorter than its screen for a while: another part of it)
            const std::string out = term::paint_region(a, X, Y, W, size_h, &seen, H - size_h, !beside, &cells);
            sent += out.size();
            whole += term::paint_region(a, X, Y, W, size_h, nullptr, H - size_h).size();
            feed(b, out);
            for (int r = 0; r < size_h; ++r)
                for (int c = 0; c < W; ++c)
                    ok = ok && toe::term::draws_same(a.screen, a.screen.row(toe::Row{H - size_h + r})[static_cast<std::size_t>(c)], b.screen,
                                                     b.screen.row(toe::Row{Y + r})[static_cast<std::size_t>(X + c)]);
            for (int r = 0; r < BH; ++r)
                for (int c = 0; c < BW; ++c)
                    if (r < Y || r >= Y + H || c < X || c >= X + W) ok = ok && b.screen.row(toe::Row{r})[static_cast<std::size_t>(c)].cp == U'#';
            if (!ok) std::printf("    differs after step %d (%d)\n", k, what);
        }
        CHECK(ok);
        std::printf("    %s: %zu bytes a change, %zu whole\n", beside ? "beside others" : "full width", sent / 1500, whole / 1500);
        CHECK(sent * 4 < whole);
    }
}

TEST("filter: queries dropped, titles prefixed, splits held") {
    term::PassFilter f;
    f.set_title_prefix("[w] ");
    std::string out;
    const std::string in = "a\x1b[c b\x1b[6n c\x1b[?2004h d\x1b]2;vim\x07 e\x1b]11;?\x1b\\ f\x1bP$qm\x1b\\ g\x1b[>q h\x1b[1;31mX";
    for (char ch : in) f.feed(std::string_view(&ch, 1), out);  // worst-case splitting
    CHECK(out == "a b c\x1b[?2004h d\x1b]2;[w] vim\x07 e f g h\x1b[1;31mX");
}

TEST("filter: ESC ESC and a lone ESC at the end are held or passed, never read past") {
    term::PassFilter f;
    f.set_title_prefix("[w] ");
    std::string out;
    f.feed("a\x1b\x1b" "b\x1b", out);
    f.feed("]2;t\x07", out);
    CHECK(out.find("[w] t") != std::string::npos);
}

TEST("filter: a long string cut between ESC and its backslash goes on when it ends, not at the next escape") {
    const std::string body = "\x1b_Ga=T,f=100,m=1;" + std::string(200, 'A');  // (long: past where it's kept without rescanning)
    {
        // ST in two reads: the string ends with the next byte, and what follows passes
        term::PassFilter f;
        std::string out;
        f.feed("ab" + body + "\x1b", out);
        CHECK(out == "ab");  // (what came before it went; the string waits for its end)
        f.feed("\\plain text, no escape in it", out);
        CHECK(out == "ab" + body + "\x1b\\plain text, no escape in it");
        f.feed("more", out);
        CHECK(out == "ab" + body + "\x1b\\plain text, no escape in it" "more");
    }
    {
        // not ST after all: the string is abandoned where it stood -- nothing lost, nothing twice
        term::PassFilter f;
        std::string out;
        f.feed(body + "\x1b", out);
        CHECK(out.empty());
        f.feed("[0mplain", out);
        CHECK(out == body + "\x1b" "[0mplain");
    }
    {
        // the 8-bit ST ends it too
        term::PassFilter f;
        std::string out;
        f.feed(body, out);
        CHECK(out.empty());
        f.feed("\x9c" "after", out);
        CHECK(out == body + "\x9c" "after");
    }
    {
        // a lone ESC outside any string: that one byte waits, no more
        term::PassFilter f;
        std::string out;
        f.feed("text\x1b", out);
        CHECK(out == "text");
        f.feed("[1mX", out);
        CHECK(out == "text\x1b[1mX");
    }
}

TEST("filter: images reach the terminal untouched -- it shows them, and it answers for them") {
    term::PassFilter f;
    std::string out;
    // a kitty image in two chunks, and a support query: as they were sent
    const std::string in = "\x1b_Ga=T,f=100,i=7,m=1;QUJD\x1b\\\x1b_Gm=0;REVG\x1b\\\x1b_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA\x1b\\";
    for (char ch : in) f.feed(std::string_view(&ch, 1), out);
    CHECK(out == in);
    // sixel (DCS q) passes as it is
    out.clear();
    f.feed("\x1bPq#0;2;0;0;0~-\x1b\\", out);
    CHECK(out == "\x1bPq#0;2;0;0;0~-\x1b\\");
    // a terminal that does kitty graphics answers the query (as kitty: OK)
    Model m = make(20, 4);
    std::string reply;
    for (auto& c : toe::term::feed_output(m, "\x1b_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA\x1b\\"))
        if (auto* w = std::get_if<toe::WriteChild>(&c)) reply += w->bytes;
    CHECK(reply == "\x1b_Gi=31;OK\x1b\\");
}

TEST("filter: plain output passes byte for byte, however it's split") {
    std::string blob;
    for (int i = 0; i < 3000; ++i)
        blob += "\x1b[3" + std::to_string(i % 8) + "mline " + std::to_string(i) + " → ☃ 漢字 \x1b]8;;https://x.y/" + std::to_string(i) +
                "\x1b\\link\x1b]8;;\x1b\\\x1b[0m\r\n";
    for (std::size_t chunk : {1, 7, 4096}) {
        term::PassFilter f;
        std::string out;
        for (std::size_t i = 0; i < blob.size(); i += chunk) f.feed(std::string_view(blob).substr(i, chunk), out);
        CHECK(out == blob);
    }
}

TEST("perf: filter + snapshot throughput") {
    std::string blob;
    for (int i = 0; i < 20000; ++i) blob += "\x1b[32mok\x1b[0m line " + std::to_string(i) + " lorem ipsum dolor sit amet\r\n";
    term::PassFilter f;
    std::string out;
    const auto t0 = std::chrono::steady_clock::now();
    f.feed(blob, out);
    const auto t1 = std::chrono::steady_clock::now();
    Model a = make(200, 50);
    feed(a, blob);
    const auto t2 = std::chrono::steady_clock::now();
    const auto snap = term::render_full(a, {});
    const auto t3 = std::chrono::steady_clock::now();
    auto ms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
    std::printf("    filter %.1f MB/s, toe fold %.1f MB/s, snapshot of %zu rows: %.2f ms (%zu KB)\n",
                blob.size() / 1e3 / ms(t1 - t0), blob.size() / 1e3 / ms(t2 - t1),
                static_cast<std::size_t>(a.screen.history_rows()), ms(t3 - t2), snap.size() / 1024);
    CHECK(out == blob);
}

TEST("saved output kept in pieces is a fresh pack of the tab, byte for byte, whatever happens") {
    Model a = make(60, 12);
    term::TranscriptCache c;
    std::string pending;
    int step = 0;
    // the tab's last `max_lines` history rows and its screen, packed from scratch
    const auto fresh = [&](int max_lines) {
        if (a.screen.on_alt_screen()) return std::string{};
        const std::int64_t hist = a.screen.viewport_to_abs(0);
        const std::int64_t n = std::min<std::int64_t>(hist, max_lines);
        std::string out;
        toe::term::pack_begin(out, a, static_cast<std::size_t>(n));
        for (std::int64_t abs = hist - n; abs < hist; ++abs) toe::term::pack_row(out, a.screen, a.screen.abs_row_cells(abs), a.screen.wrapped_abs(abs));
        toe::term::pack_end(out, a);
        return out;
    };
    const auto settle = [&](int max_lines, int budget) {
        int rounds = 0;
        while (!c.update(a, max_lines, budget) && rounds < 10000) ++rounds;
        return c.pack(a, max_lines) == fresh(max_lines);
    };
    const auto chunks = [&](const std::string& s) {  // fed in uneven pieces, the cache kept up between
        for (std::size_t i = 0; i < s.size();) {
            const std::size_t n = std::min<std::size_t>(s.size() - i, 1 + (step++ * 37) % 300);
            feed(a, std::string_view(s).substr(i, n));
            i += n;
            (void)c.update(a, 400, 7);
        }
    };
    std::string lines;
    for (int i = 0; i < 900; ++i)
        lines += (i % 5 ? "" : "\x1b[3" + std::to_string(i % 7 + 1) + "m") + "line " + std::to_string(i) + (i % 11 ? " text" : std::string(140, 'w')) +
                 "\x1b[0m\r\n";
    chunks(lines);
    CHECK(settle(400, 7));
    CHECK(settle(150, 3));  // (fewer lines wanted: it drops the oldest)
    CHECK(settle(2000, 50));
    toe::term::resize(a, toe::Extent{80, 14});  // a resize rewrites history: painted anew
    CHECK(settle(400, 9));
    chunks("after the resize\r\nmore\r\n");
    CHECK(settle(400, 9));
    feed(a, "\x1b[2J\x1b[3J\x1b[H");  // `clear`
    CHECK(settle(400, 9));
    chunks(lines);
    CHECK(settle(400, 5));
    feed(a, "\x1b[?1049hfull screen\r\n");  // a full-screen program
    CHECK(settle(400, 5));
    feed(a, "\x1b[?1049l");
    CHECK(settle(400, 5));
}

TEST("term: a command's rows stay on its line as a full history drops rows off the top (in pieces, in one read, through a clear and a full-screen program)") {
    const auto mark = [](char k, std::string_view arg = {}) {
        return std::string("\x1b]133;") + k + (arg.empty() ? std::string{} : ";" + std::string(arg)) + "\x1b\\";
    };
    for (const bool one_read : {false, true}) {
        toe::term::Config cfg;
        cfg.scrollback_lines = 50;
        Model m{cfg, toe::Extent{40, 10}};
        std::string all;
        const auto put = [&](const std::string& s) {
            if (one_read) all += s;
            else feed(m, s);
        };
        const auto flush = [&] { feed(m, std::exchange(all, {})); };
        const auto run = [&](const std::string& cmd, int lines, bool done = true) {
            put(mark('A') + "$ " + mark('B') + cmd + "\r\n" + mark('C'));  // (C after Enter's newline, as shells send it)
            for (int i = 0; i < lines; ++i) put("out " + std::to_string(i) + "\r\n");
            if (done) put(mark('D', "0"));
        };
        const auto typed = [&](const toe::term::CommandBlock& b) {  // as a host reads it back: from the block's rows
            std::string s = m.screen.text_between_abs(b.input_row, b.output_row, b.input_col);
            while (!s.empty() && (s.back() == ' ' || s.back() == '\n')) s.pop_back();
            return s;
        };
        run("first", 5);
        run("second", 200);  // far more than the history holds
        run("third", 3);
        flush();
        {
            const auto* b = m.commands.last_completed();
            CHECK(b != nullptr);
            if (b) CHECK(typed(*b) == "third");
        }
        run("fourth", 30, false);  // still running, its line still in the history
        flush();
        {
            const auto* b = m.commands.in_progress();
            CHECK(b != nullptr);
            if (b) CHECK(typed(*b) == "fourth");
        }
        for (int i = 0; i < 100; ++i) put("more " + std::to_string(i) + "\r\n");  // ...and gone from it: running all the same
        flush();
        {
            const auto* b = m.commands.in_progress();
            CHECK(b != nullptr);
            if (b) CHECK(b->line == "fourth" && b->prompt_row == 0 && b->output_row == 0);
            CHECK(m.commands.size() == 1);  // (nothing of the ones before it is left)
        }
        put(mark('D', "0"));
        run("fifth", 2);
        put("\x1b[3J");  // the history, cleared: what's on the screen keeps its rows
        flush();
        {
            const auto* b = m.commands.last_completed();
            CHECK(b != nullptr);
            if (b) CHECK(typed(*b) == "fifth");
        }
        put("\x1b[?1049hfull\r\nscreen\r\n\x1b[?1049l");  // a full-screen program, and back
        run("sixth", 80);
        run("seventh", 1);
        flush();
        {
            const auto* b = m.commands.last_completed();
            CHECK(b != nullptr);
            if (b) CHECK(typed(*b) == "seventh");
        }
        toe::term::resize(m, toe::Extent{30, 8});  // a resize remaps them itself: not twice
        run("eighth", 70);
        run("ninth", 1);
        flush();
        {
            const auto* b = m.commands.last_completed();
            CHECK(b != nullptr);
            if (b) CHECK(typed(*b) == "ninth");
        }
        run("tenth", 20);
        run("eleventh", 1);
        flush();
        toe::term::set_max_history(m, 12);  // a smaller history: its oldest rows go
        {
            const auto* b = m.commands.last_completed();
            CHECK(b != nullptr);
            if (b) CHECK(typed(*b) == "eleventh");
        }
        run("twelfth", 40);
        run("last", 1);
        flush();
        {
            const auto* b = m.commands.last_completed();
            CHECK(b != nullptr);
            if (b) CHECK(typed(*b) == "last");
        }
    }
}
