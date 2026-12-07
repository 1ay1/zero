#include "zero/ui/inline.hpp"
#include "zt.hpp"

using zero::ui::fit_path;
using zero::ui::text_width;

TEST("stage_card: compact leaves the cards room, never collapses") {
    const auto a = zero::ui::stage_card(120, 35, 16, false), b = zero::ui::stage_card(120, 35, 16, true);
    CHECK(a.h >= 12 && a.y + a.h <= 35);
    CHECK(b.h >= 7 && b.h < a.h && b.y > a.y);
    const auto c = zero::ui::stage_card(120, 35, 2, true);
    CHECK(c.h >= 7);
}

TEST("colour depth: macOS Terminal gets palette colours, every 24-bit terminal its RGB") {
    using zero::ui::wants_256;
    CHECK(wants_256("Apple_Terminal", ""));             // Terminal before macOS 26: 256 colours
    CHECK(!wants_256("Apple_Terminal", "truecolor"));   // macOS 26's says it does 24-bit
    CHECK(!wants_256("iTerm.app", ""));
    CHECK(!wants_256("ghostty", "truecolor"));
    CHECK(!wants_256("", ""));
    zero::ui::Canvas cv(2, 1, {0xcba6f7, 0x1e1e2e});
    const std::string rgb = cv.render(0);
    CHECK(rgb.find("38;2;203;166;247") != std::string::npos && rgb.find("38;5;") == std::string::npos);
    zero::ui::set_colors_256(true);
    const std::string pal = cv.render(0);
    zero::ui::set_colors_256(false);
    CHECK(pal.find("38;2;") == std::string::npos && pal.find("48;2;") == std::string::npos);
    CHECK(pal.find(";38;5;") != std::string::npos && pal.find(";48;5;") != std::string::npos);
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

namespace {
int bar_width = 0;  // the last bar_text canvas, in cells
std::string bar_text(int width, int current = 2) {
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
            w.tabs.push_back(t);
        }
        return w;
    }();
    zero::ui::BarView v;
    v.window = &w;
    v.current_tab = static_cast<std::uint32_t>(current + 1);
    v.menu_word = false;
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

TEST("bar: tabs give up the least first, and yours keeps its name longest") {
    // wide: every name whole
    const auto w120 = bar_text(120);
    CHECK(has(w120, " backend-service ") && has(w120, " documentation ") && has(w120, " notes "));
    // narrower: names shorten evenly, all still there
    const auto w80 = bar_text(80);
    CHECK(has(w80, " 1 zero") && has(w80, "6 no") && has(w80, " 3 backend"));
    CHECK(!has(w80, "‹") && !has(w80, "›"));
    // narrower still: far tabs to their number; yours named; nothing hidden
    const auto w60 = bar_text(60);
    CHECK(has(w60, " 3 backend") && !has(w60, "‹") && has(w60, " 6 "));
    // then scrolling around yours, which stays named
    const auto w44 = bar_text(44);
    CHECK((has(w44, "‹") || has(w44, "›")) && has(w44, " 3 ba"));
    // at every width: the bar is exactly the width, ＋ and the prefix chip show, yours shows
    for (int width = 16; width <= 140; ++width) {
        const auto s = bar_text(width);
        CHECK(bar_width == width);
        CHECK(has(s, "⚡"));  // (an overflowing row squeezed the chip's glyph out)
        CHECK(has(s, "＋") && has(s, "⌃B") && has(s, " 3"));
    }
}
