#include <random>

#include <toe/term/update.hpp>
#include <maya/style/quantize.hpp>

#include "zero/core/frame_key.hpp"
#include "zero/ui/inline.hpp"
#include "zero/ui/overlay.hpp"
#include "zt.hpp"
#include "zero/core/glyph.hpp"

using zero::ui::fit_path;
using zero::ui::text_width;

TEST("canvas: curly underline, its colour, strike and overline reach the terminal") {
    using zero::ui::Canvas;
    using zero::ui::Style;
    Style st;
    st.underline = true;
    st.underline_style = 3;
    st.underline_color = 0x010203;
    st.strike = st.overline = true;
    Canvas cv(4, 1, Style{});
    cv.text(0, 0, "ab", st);
    const std::string out = cv.render(0);
    CHECK(out.find(";4:3") != std::string::npos && out.find(";58;2;1;2;3") != std::string::npos);
    CHECK(out.find(";9") != std::string::npos && out.find(";53") != std::string::npos);
    Canvas plain(4, 1, Style{});
    plain.text(0, 0, "ab", Style{});
    CHECK(plain.render(0).find(";58;") == std::string::npos);
}

TEST("canvas: a diff, with rows shifted first, leaves a terminal as a whole drawing does -- wide glyphs and colours too") {
    using zero::ui::Canvas;
    using zero::ui::Style;
    constexpr int W = 24, H = 9;
    std::mt19937 rng(7);
    const auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
    toe::term::Model a{toe::term::Config{}, toe::Extent{W, H}}, b{toe::term::Config{}, toe::Extent{W, H}};
    const Style plain{zero::proto::kDefaultColor, zero::proto::kDefaultColor};
    Canvas prev(W, H, plain);
    (void)toe::term::feed_output(a, prev.render(0));
    bool same = true;
    for (int k = 0; k < 400; ++k) {
        Canvas next = prev;
        std::string out;
        if (pick(2)) {
            const int top = pick(4), rows = 3 + pick(H - top - 2), by = (pick(2) ? 1 : -1) * (1 + pick(rows - 1));
            next.shift(top, rows, by);
            prev.shift(top, rows, by);
            out = "\x1b[0m\x1b[" + std::to_string(top + 1) + ';' + std::to_string(top + rows) + "r\x1b[" + std::to_string(top + 1) + ";1H\x1b[" +
                  std::to_string(std::abs(by)) + (by > 0 ? 'L' : 'M') + "\x1b[r";
        }
        for (int n = pick(4); n > 0; --n) {
            Style st = plain;
            if (pick(2)) st.bg = 0x203040;
            static constexpr std::string_view words[] = {"word", "漢字", " ", "é漢x", "    "};
            next.text(pick(W), pick(H), words[pick(5)], st);
        }
        (void)toe::term::feed_output(a, out + next.render_diff(prev, 0));
        (void)toe::term::feed_output(b, next.render(0));
        for (int r = 0; r < H; ++r)
            for (int c = 0; c < W; ++c) {
                const auto& x = a.screen.row(toe::Row{r})[static_cast<std::size_t>(c)];
                const auto& y = b.screen.row(toe::Row{r})[static_cast<std::size_t>(c)];
                same = same && (x.cp ? x.cp : U' ') == (y.cp ? y.cp : U' ') && x.width == y.width && x.pen == y.pen;
            }
        prev = std::move(next);
    }
    CHECK(same);
}

TEST("canvas: an accent stays on its letter (a decomposed name, a CJK name, a mark after a wide glyph)") {
    using zero::ui::Canvas;
    using zero::ui::Style;
    Canvas cv(12, 1, Style{});
    // café with e + U+0301, then a wide glyph with U+3099 (a dakuten) after it, then "a" + U+0323 + U+0302
    const int end = cv.text(0, 0, "cafe\xcc\x81 \xe3\x81\x8b\xe3\x82\x99 a\xcc\xa3\xcc\x82", Style{});
    CHECK(end == 9);  // marks add no cells
    const std::string out = cv.render(0);
    CHECK(out.find("e\xcc\x81") != std::string::npos);
    CHECK(out.find("\xe3\x81\x8b\xe3\x82\x99") != std::string::npos);
    CHECK(out.find("a\xcc\xa3\xcc\x82") != std::string::npos);
    // a canvas drawn over again, differently: only the rows that changed come out, and the accent is part of the change
    Canvas plain(12, 1, Style{});
    plain.text(0, 0, "cafe ", Style{});
    CHECK(cv.render_diff(plain, 0).find("e\xcc\x81") != std::string::npos);
    CHECK(cv.render_diff(cv, 0).empty());
    // a variation selector and a joiner are not drawn on (a terminal that clusters them takes fewer cells)
    Canvas j(6, 1, Style{});
    j.text(0, 0, "\xe2\x9d\xa4\xef\xb8\x8f", Style{});
    CHECK(j.render(0).find("\xef\xb8\x8f") == std::string::npos);
    // a flag and a skin tone: a terminal that clusters them draws fewer cells than one that doesn't, so a flag is its two letters and a tone isn't drawn
    Canvas f(12, 1, Style{});
    CHECK(f.text(0, 0, "\xf0\x9f\x87\xa9\xf0\x9f\x87\xaa x \xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd", Style{}) == 7);  // "DE x " and a thumb (the tone adds no cell)
    const std::string fr = f.render(0);
    CHECK(fr.find("DE x") != std::string::npos);
    CHECK(fr.find("\xf0\x9f\x8f\xbd") == std::string::npos && fr.find("\xf0\x9f\x87") == std::string::npos);
    CHECK(text_width("\xf0\x9f\x87\xa9\xf0\x9f\x87\xaa") == 2 && text_width("\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd") == 2);
}

TEST("clusters: on a terminal that draws them whole, a family, a flag, a tone and a heart's emoji form each take the cells toe counts for them") {
    using zero::ui::Canvas;
    using zero::ui::Style;
    namespace gl = zero::glyph;
    const std::string family = "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7";  // man ZWJ woman ZWJ girl
    const std::string flag = "\xf0\x9f\x87\xa9\xf0\x9f\x87\xaa";                                               // DE
    const std::string thumb = "\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd";                                              // thumbs up, medium skin
    const std::string heart = "\xe2\x9d\xa4\xef\xb8\x8f";                                                        // red heart + VS16
    // toe's count (what a program's screen holds) never depends on the terminal
    for (const auto* s : {&family, &flag, &thumb, &heart}) {
        const auto g = gl::next(*s, 0);
        CHECK(g.len == s->size() && g.width == 2);
    }
    CHECK(gl::next("e\xcc\x81x", 0).len == 3 && gl::next("e\xcc\x81x", 0).width == 1);  // (an accent joins its letter, not the next)
    CHECK(gl::next("ab", 0).len == 1);
    gl::set_clusters(true);
    CHECK(text_width(family) == 2 && text_width(flag) == 2 && text_width(thumb) == 2 && text_width(heart) == 2);
    Canvas cv(12, 1, Style{});
    CHECK(cv.text(0, 0, family + " " + flag + " " + thumb + " " + heart, Style{}) == 11);
    const std::string out = cv.render(0);
    CHECK(out.find(family) != std::string::npos && out.find(flag) != std::string::npos);  // (whole: the terminal joins them)
    CHECK(out.find(thumb) != std::string::npos && out.find(heart) != std::string::npos);
    // a cluster cut by the edge isn't half drawn
    Canvas tight(3, 1, Style{});
    CHECK(tight.text(0, 0, "a" + family + family, Style{}) == 3);
    gl::set_clusters(false);
    // the same text where it doesn't: a row of the cells zero counted, nothing joined
    Canvas plain(20, 1, Style{});
    plain.put_glyph(0, 0, 0x2764, 2, "\xef\xb8\x8f", Style{});  // a heart a screen made two cells wide
    plain.put(2, 0, U'x', 1, Style{});
    const std::string pr = plain.render(0);
    CHECK(pr.find("\xef\xb8\x8f") == std::string::npos);
    CHECK(plain.cp_at(1, 0) == U' ' && plain.cp_at(2, 0) == U'x');
    // on its way to maya's layout: a flag is its letters and a tone is gone; where clusters are drawn whole a wide one is a single wide stand-in
    CHECK(zero::ui::for_layout("a" + flag + "b" + thumb) == "aDEb\xf0\x9f\x91\x8d");
    CHECK(zero::ui::for_layout("plain \xe2\x94\x80 \xc3\xa9") == "plain \xe2\x94\x80 \xc3\xa9");
    gl::set_clusters(true);
    const std::string lay = zero::ui::for_layout("a" + family + "b");
    CHECK(lay.size() == 6 && lay[0] == 'a' && lay[5] == 'b');  // (a, one 4-byte stand-in, b)
    char32_t base = 0;
    std::string_view joined;
    const auto cp = static_cast<char32_t>(((static_cast<unsigned char>(lay[1]) & 7) << 18) | ((static_cast<unsigned char>(lay[2]) & 63) << 12) |
                                          ((static_cast<unsigned char>(lay[3]) & 63) << 6) | (static_cast<unsigned char>(lay[4]) & 63));
    CHECK(zero::ui::cluster_of(cp, base, joined) && base == 0x1F468 && joined == family.substr(4));
    CHECK(zero::ui::next_unit(family + "x", 0).len == family.size() && zero::ui::next_unit(family + "x", 0).width == 2);
    gl::set_clusters(false);
}

TEST("colour depth: macOS Terminal gets palette colours, every 24-bit terminal its RGB") {
    using zero::ui::wants_256;
    CHECK(wants_256("Apple_Terminal", ""));             // Terminal before macOS 26: 256 colours
    CHECK(!wants_256("Apple_Terminal", "truecolor"));   // macOS 26's says it does 24-bit
    CHECK(!wants_256("iTerm.app", ""));
    CHECK(!wants_256("ghostty", "truecolor"));
    CHECK(!wants_256("", ""));
    CHECK(wants_256("", "", "xterm-256color", true));   // over ssh, and it showed nothing: any terminal has 256
    CHECK(!wants_256("", "", "xterm-kitty", true));
    CHECK(!wants_256("", "truecolor", "xterm-256color", true));
    CHECK(wants_256("", "", "screen.xterm-256color"));   // GNU screen
    zero::ui::Canvas cv(2, 1, {0xcba6f7, 0x1e1e2e});
    const std::string rgb = cv.render(0);
    CHECK(rgb.find("38;2;203;166;247") != std::string::npos && rgb.find("38;5;") == std::string::npos);
    zero::ui::set_colors_256(true);
    const std::string pal = cv.render(0);
    zero::ui::set_colors_256(false);
    CHECK(pal.find("38;2;") == std::string::npos && pal.find("48;2;") == std::string::npos);
    CHECK(pal.find(";38;5;") != std::string::npos && pal.find(";48;5;") != std::string::npos);
}

TEST("colour depth: what a program drew in 24-bit reaches a 256-colour terminal in the nearest of its own, all else as it came") {
    using zero::ui::nearest_colors;
    const auto idx = [](int r, int g, int b) { return std::to_string(maya::color::nearest_256(r, g, b)); };
    const std::string fg = "38;5;" + idx(203, 166, 247), bg = "48;5;" + idx(30, 30, 46);
    CHECK(nearest_colors("a\x1b[38;2;203;166;247mb") == "a\x1b[" + fg + "mb");
    CHECK(nearest_colors("\x1b[0;1;38;2;203;166;247;48;2;30;30;46;4mx") == "\x1b[0;1;" + fg + ";" + bg + ";4mx");
    CHECK(nearest_colors("\x1b[38:2::203:166:247m\x1b[48:2:30:30:46m") == "\x1b[" + fg + "m\x1b[" + bg + "m");
    CHECK(nearest_colors("\x1b[4;58;2;1;2;3mu\x1b[58:2::1:2:3mv") == "\x1b[4muv");  // (an underline takes its text's; never a stray reset)
    CHECK(nearest_colors("\x1b[38;5;48;2mx\x1b[48;2;30;30;46m") == "\x1b[38;5;48;2mx\x1b[" + bg + "m");  // (palette colour 48, then faint)
    for (const std::string same : {"plain", "\x1b[m", "\x1b[1;31;100mx\x1b[0m", "\x1b[38;5;141mx", "\x1b[4:3mx", "\x1b[8;2;3t", "\x1b[38;2;1mx", "\x1b[38;2;1",
                                   "\x1b]11;?\x1b\\\x1b[?2026h\x1b[2;5H"})
        CHECK(nearest_colors(same) == same);
}

TEST("fit_path: a path of thousands of folders (a program's OSC 7) costs nothing") {
    std::string p = "~";
    for (int i = 0; i < 5000; ++i) p += "/dir" + std::to_string(i);
    const std::string r = fit_path(p, 30);
    CHECK(text_width(r) <= 30);
    CHECK(r.ends_with("dir4999"));
}

TEST("fit_path: megabytes of slashes cost what the last 4 KiB do") {
    const std::string p = "~" + std::string(8u << 20, '/') + "last";
    const std::string r = fit_path(p, 30);
    CHECK(text_width(r) <= 30);
    CHECK(r.ends_with("last"));
}

TEST("zero ls: the columns line up whatever the names are written in") {
    zero::proto::Windows ws;
    auto& w = ws.list.emplace_back();
    w.name = "w";
    for (const char* label : {"api", "漢字漢字", "漢字漢字漢字漢字漢字漢字"}) {
        auto& t = w.tabs.emplace_back();
        t.label = label;
        t.program = "vim";
    }
    std::string plain;  // (its styles taken off)
    const std::string s = zero::ui::table(ws, 100, 0);
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '\x1b') plain += s[i];
        else while (i + 1 < s.size() && s[i] != 'm') ++i;
    }
    int rows = 0;
    for (std::size_t at = 0; (at = plain.find("vim", at)) != std::string::npos; ++at, ++rows) {
        const std::size_t bol = plain.rfind('\n', at) + 1;
        CHECK(text_width(std::string_view(plain).substr(bol, at - bol)) == 4 + 2 + 18 + 1);
    }
    CHECK(rows == 3);
}

TEST("fit_path: the last folder survives, whatever the width") {
    CHECK(fit_path("~/Projects/zero", 40) == "~/Projects/zero");
    CHECK(fit_path("~/Projects/zero", 15) == "~/Projects/zero");
    CHECK(fit_path("~/Projects/zero", 14) == "~/P/zero");
    CHECK(fit_path("~/Projects/zero/src/ui", 12) == "~/P/z/src/ui");
    CHECK(fit_path("~/Projects/zero/src/ui", 10) == "~/P/z/s/ui");
    CHECK(fit_path("~/Projects/zero/src/ui", 8) == "~/…/s/ui");
    CHECK(fit_path("~/Projects/zero/src/ui", 6) == "~/…/ui");
    CHECK(fit_path("/usr/local/share/applications", 20) == "/u/l/s/applications");
    CHECK(fit_path("~/.config/hypr", 10) == "~/.c/hypr");
    CHECK(fit_path("~/a/averyveryverylongname", 8) == "…ongname");
    CHECK(fit_path("~/Projekte/漢字漢字", 12) == "~/P/漢字漢字");
    CHECK(fit_path("~/Projekte/漢字漢字", 10) == "…/漢字漢字");
    CHECK(fit_path("/home/ayush/Projects/zero", 18) == "/h/a/Projects/zero");
    CHECK(fit_path("/home/ayush/Projects/zero", 17) == "/…/Projects/zero");
    CHECK(fit_path("anything", 0).empty());
    for (int w = 1; w < 30; ++w) CHECK(text_width(fit_path("~/Projects/zero/external/toe/src", w)) <= w);
}

TEST("frame focus labels: digits then letters") {
    using zero::frame_key::label;
    using zero::frame_key::position;
    CHECK(label(1) == U'1' && label(9) == U'9');
    CHECK(label(10) == U'a' && label(35) == U'z' && label(36) == 0);
    CHECK(position(U'1') == 1 && position(U'9') == 9);
    CHECK(position(U'a') == 10 && position(U'z') == 35 && position(U'A') == 10);
    CHECK(position(U'0') == 0 && position(U'!') == 0);
}

namespace {
int bar_width = 0;  // the last bar_text canvas, in cells
std::string bar_text(int width, int current = 2, int tab_count = 6, int others = 0, int hidden = 0,
                     std::string_view toast = {}, bool other_sized = false, std::string_view tab_pill = "folder",
                     bool custom_first = false, bool duplicate_folders = false, bool same_folder = false) {
    static zero::proto::WindowInfo w = [] {
        zero::proto::WindowInfo w;
        w.name = "zero";
        const char* labels[] = {"zero", "frontend", "backend-service", "documentation", "infrastructure-terraform", "notes"};
        std::uint32_t id = 1;
        for (const char* l : labels) {
            zero::proto::TabInfo t;
            t.id = id++;
            t.label = l;
            t.program = "bash";
            t.cwd = std::string("/work/") + l;
            t.title = std::string("title-") + l;
            w.tabs.push_back(t);
        }
        return w;
    }();
    auto window = w;
    window.tabs.resize(static_cast<std::size_t>(tab_count));
    if (custom_first && !window.tabs.empty()) window.tabs[0].name = "named";
    if (duplicate_folders && window.tabs.size() >= 2) {
        window.tabs[0].cwd = "/a/zero";
        window.tabs[1].cwd = "/b/zero";
    }
    if (same_folder && window.tabs.size() >= 3) {  // three tabs in /web: vim, a running npm, an idle shell
        for (int k = 0; k < 3; ++k) window.tabs[static_cast<std::size_t>(k)].cwd = "/work/web";
        window.tabs[0].program = "nvim";
        window.tabs[1].running = true;
        window.tabs[1].command = "npm run dev";
    }
    zero::ui::BarView v;
    v.window = &window;
    v.current_tab = static_cast<std::uint32_t>(current + 1);
    v.tab_pill = tab_pill;
    v.menu_word = false;
    v.others = others;
    (void)hidden;  // (no hidden shells any more: the parameter stays for the call sites)
    v.toast = toast;
    v.other_sized = other_sized;
    v.other_size = {80, 24};
    const auto cv = zero::ui::bar(v, width);
    bar_width = cv.width();
    std::string s;
    for (int x = 0; x < cv.width(); ++x) {
        const char32_t cp = cv.cp_at(x, 0);
        if (cp == 0) continue;
        if (text_width(std::string_view(reinterpret_cast<const char*>(u8"\uff0b"))) == 2 && (cp == U'⚡' || cp == U'＋')) ++x;  // (its second cell)
        if (cp < 0x80) s += static_cast<char>(cp);
        else if (cp < 0x800) s += static_cast<char>(0xc0 | (cp >> 6)), s += static_cast<char>(0x80 | (cp & 0x3f));
        else s += static_cast<char>(0xe0 | (cp >> 12)), s += static_cast<char>(0x80 | ((cp >> 6) & 0x3f)), s += static_cast<char>(0x80 | (cp & 0x3f));
    }
    return s;
}
bool has(const std::string& s, std::string_view part) { return s.find(part) != std::string::npos; }
}  // namespace

TEST("bar: a decomposed tab name keeps its accent, in the bar and on the next cell") {
    zero::proto::WindowInfo w;
    w.name = "w";
    for (std::uint32_t id = 1; id <= 2; ++id) {
        zero::proto::TabInfo t;
        t.id = id;
        t.name = id == 1 ? "cafe\xcc\x81" : "next";
        t.label = t.name;
        t.program = "bash";
        t.cwd = "/work/x";
        w.tabs.push_back(t);
    }
    zero::ui::BarView v;
    v.window = &w;
    v.current_tab = 1;
    v.menu_word = false;
    const auto cv = zero::ui::bar(v, 80);
    const std::string out = cv.render(0);
    CHECK(out.find("e\xcc\x81") != std::string::npos);  // the accent is on its e
    CHECK(out.find("\xcc\x81 ") != std::string::npos || out.find("\xcc\x81\x1b") != std::string::npos);
    CHECK(cv.width() == 80);
}

TEST("bar: visible tabs keep readable names and scroll when they do not fit") {
    // wide: every name whole
    const auto w120 = bar_text(120);
    CHECK(has(w120, " backend-service ") && has(w120, " documentation ") && has(w120, " notes "));
    // narrower: shorten names, but keep each tab named
    const auto w80 = bar_text(80);
    CHECK((has(w80, "‹") || has(w80, "›")) && has(w80, " 3 backend"));
    // when the names still do not fit, scroll distant tabs out instead of hiding their names
    const auto w60 = bar_text(60);
    CHECK((has(w60, "‹") || has(w60, "›")) && has(w60, " 3 backend"));
    CHECK(has(w60, " 4 doc") && !has(w60, " 6 "));
    // the current tab remains named on a very narrow bar
    const auto w44 = bar_text(44);
    CHECK((has(w44, "‹") || has(w44, "›")) && has(w44, " 3 backend"));

    // The sharing indicator gives up its space before tab names.
    const auto sharing = bar_text(80, 0, 2, 2, 2);
    CHECK(has(sharing, " 1 zero") && has(sharing, " 2 frontend"));
    const std::string long_toast = "server recovered after a very long terminal config error";
    const auto crowded = bar_text(80, 0, 2, 2, 2, long_toast, true);
    CHECK(has(crowded, " 1 zero") && has(crowded, " 2 frontend") && has(crowded, "↕"));
    CHECK(has(crowded, "server recovered") && !has(crowded, long_toast));
    CHECK(!has(crowded, "80×24"));

    // The compact/full chrome transition must not collapse the selected name.
    CHECK(has(bar_text(24), " 3 backend"));
    CHECK(has(bar_text(30), " 3 backend"));
    const auto tiny = bar_text(16, 0, 2, 2, 2);
    CHECK(has(tiny, " 1 z") && has(tiny, "＋") && has(tiny, "⌃A"));

    // at every width the canvas stays exact and the main controls remain present
    for (int width = 16; width <= 140; ++width) {
        const auto s = bar_text(width);
        CHECK(bar_width == width);
        CHECK(has(s, "⚡"));
        CHECK(has(s, "＋") && has(s, "⌃A") && has(s, " 3"));
    }
}

TEST("bar: tab pill label modes honor folder default and explicit names") {
    const auto folder = bar_text(160);
    CHECK(has(folder, " 3 backend-service "));
    const auto program = bar_text(160, 2, 6, 0, 0, {}, false, "program");
    CHECK(has(program, " 3 bash "));
    const auto title = bar_text(160, 2, 6, 0, 0, {}, false, "title");
    CHECK(has(title, " 3 title-backend-service "));
    const auto named = bar_text(160, 0, 6, 0, 0, {}, false, "program", true);
    CHECK(has(named, " 1 named "));
    const auto duplicates = bar_text(160, 2, 6, 0, 0, {}, false, "folder", false, true);
    CHECK(has(duplicates, "a/zero") && has(duplicates, "b/zero"));
    // the same folder: what runs in each tells them apart; an idle shell keeps the name
    const auto same = bar_text(160, 2, 4, 0, 0, {}, false, "folder", false, false, true);
    CHECK(has(same, " 1 web · nvim ") && has(same, " 2 web · npm ") && has(same, " 3 web "));
}

TEST("settings navigation: narrow section controls stay reachable") {
    using namespace zero::ui;
    std::vector<SettingSection> sections{
        {"general", "General", "General", "◆", "", 0}, {"look", "Look", "Look", "◉", "", 0},
        {"bar", "Tab bar", "Bar", "─", "", 0}, {"mouse", "Mouse & scrolling", "Mouse", "↕", "", 0},
        {"tabs", "Tabs", "Tabs", "◫", "", 0}, {"notify", "Notifications", "Notify", "!", "", 0}};
    std::vector<SettingRow> settings;
    for (std::size_t i = 0; i < sections.size(); ++i) {
        SettingRow row;
        row.section = sections[i].key;
        row.sec = static_cast<int>(i);
        row.label = "Setting " + sections[i].title;
        row.help = "A setting for this page.";
        row.choices = {"off", "on"};
        settings.push_back(std::move(row));
    }
    PanelView view;
    view.mode = PanelMode::settings;
    view.settings = &settings;
    view.sections = &sections;
    for (int selected = 0; selected < static_cast<int>(sections.size()); ++selected) {
        view.selected = selected;
        const Canvas cv = panel(view, 19, 16);  // the icons alone need more room: use the section stepper
        std::vector<bool> reachable(sections.size());
        for (int y = 0; y < cv.height(); ++y)
            for (int x = 0; x < cv.width(); ++x) {
                const Target t = cv.hit(x, y);
                if (t.hit == Hit::setting_section && t.index >= 0 && t.index < static_cast<int>(sections.size()))
                    reachable[static_cast<std::size_t>(t.index)] = true;
            }
        CHECK(reachable[static_cast<std::size_t>(selected)]);
        if (selected > 0) CHECK(reachable[static_cast<std::size_t>(selected - 1)]);
        if (selected + 1 < static_cast<int>(sections.size())) CHECK(reachable[static_cast<std::size_t>(selected + 1)]);
    }
}

TEST("window and shell panels: live preview stays above a full-width list") {
    using namespace zero::ui;
    const PanelLayout wide = panel_layout(100, 24, 4, true);
    CHECK(wide.stacked && wide.preview_above && wide.list_w == 98 && wide.pv_w == 96);
    CHECK(wide.pv_y == 1 && wide.list_y > wide.pv_y + wide.pv_h && wide.list_rows == 4);

    const PanelLayout compact = panel_layout(92, 24, 4, true);
    CHECK(compact.stacked && compact.preview_above && compact.list_w == 90 && compact.pv_w == 88);

    const PanelLayout narrow = panel_layout(80, 24, 4, true);
    CHECK(narrow.stacked && narrow.preview_above && narrow.pv_w == 76 && narrow.pv_y == 1);

    const PanelLayout tight = panel_layout(72, 8, 7, true);
    CHECK(tight.pv_w == 0 && tight.list_rows > 0);
    CHECK(panel_height(4, 24, 80, true) == 24);

    // Several windows: every row shows (no scrolling the list under a
    // preview that still has room); the preview keeps at least a third.
    const PanelLayout many = panel_layout(100, 40, 14, true);
    CHECK(many.list_rows == 14 && many.pv_h >= 37 / 3);
    const PanelLayout lots = panel_layout(100, 40, 80, true);
    CHECK(lots.list_rows > 0 && lots.pv_h >= 37 / 3 && lots.list_rows + lots.pv_h + 1 == 37);

    // Panels without a live window preview keep their compact layout.
    const PanelLayout compact_panel = panel_layout(140, 24, 4);
    CHECK(!compact_panel.stacked && !compact_panel.preview_above && compact_panel.pv_x > compact_panel.list_w);
    CHECK(panel_height(4, 24, 140, false) == 15);

    const PanelLayout wide_window_panel = panel_layout(140, 24, 5, true);
    CHECK(wide_window_panel.stacked && wide_window_panel.preview_above && wide_window_panel.list_w == 138 &&
          wide_window_panel.pv_w == 136 && wide_window_panel.list_rows == 5);
    CHECK(panel_height(4, 24, 140, true) == 24);
    CHECK(panel_height(4, 4, 20, false) == 4);  // (a terminal shorter than a panel: what it has)
}

TEST("the map: the scroll arrows stand on the list's first and last row, under the preview") {
    using namespace zero::ui;
    zero::proto::Windows ws;
    for (std::uint32_t i = 1; i <= 30; ++i) {
        zero::proto::WindowInfo w;
        w.id = i;
        w.name = "w" + std::to_string(i);
        ws.list.push_back(std::move(w));
    }
    PanelView v;
    v.windows = &ws;
    v.selected = v.scroll = 5;
    const PanelLayout L = panel_layout(100, 30, map_rows(v.mode, 30), true);
    CHECK(L.preview_above && L.list_y > 1);
    const Canvas cv = panel(v, 100, 30);
    CHECK(cv.cp_at(L.list_w, L.list_y) == U'▲');
    CHECK(cv.cp_at(L.list_w, L.list_y + L.list_rows - 1) == U'▼');

    // ...over nothing: find's results end one column before them
    std::vector<Found> found;
    for (int i = 0; i < 30; ++i) {
        found.emplace_back();
        found.back().title = "Accent";
        found.back().detail = "setting";
    }
    v.mode = PanelMode::search;
    v.found = &found;
    v.scroll = 0;
    const PanelLayout F = panel_layout(100, 30, map_rows(v.mode, 30), true);
    const Canvas fv = panel(v, 100, 30);
    for (const int y : {F.list_y, F.list_y + F.list_rows - 1}) CHECK(fv.cp_at(F.list_w - 1, y) == U'g');
    CHECK(fv.cp_at(F.list_w, F.list_y + F.list_rows - 1) == U'▼');
}

TEST("preview: the cursor on a wide glyph takes both its cells, and moves nothing") {
    zero::proto::ScreenShot shot;
    shot.rows = {{{"中" "e\u0301x"}}};
    shot.cols = 10;
    shot.cursor = true;
    const zero::proto::HistoryView hv;
    auto cv = zero::ui::history_frame(hv, shot, 10, 3, 0, 1, 10, 2, 0xcba6f7);
    CHECK(cv.wide_at(0, 0) && cv.cp_at(0, 0) == U'中');
    CHECK(cv.cp_at(2, 0) == U'e' && cv.cp_at(3, 0) == U'x');
    shot.cursor_col = 2;
    cv = zero::ui::history_frame(hv, shot, 10, 3, 0, 1, 10, 2, 0xcba6f7);
    CHECK(cv.render(0).find("e\u0301") != std::string::npos);  // (the accent under it stays)
}
