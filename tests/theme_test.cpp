#include <set>

#include "zero/client/settings.hpp"
#include "zero/ui/theme.hpp"
#include "zt.hpp"

using namespace zero;
using namespace zero::client;

namespace {
double lum(std::uint32_t c) {
    const auto ch = [](std::uint32_t v) { return static_cast<double>(v) / 255.0; };
    return 0.2126 * ch(c >> 16 & 255) + 0.7152 * ch(c >> 8 & 255) + 0.0722 * ch(c & 255);
}
}  // namespace

TEST("themes: zero's own first, then every maya scheme, each slug unique and a VIBE word") {
    const auto& t = ui::themes();
    CHECK(t.size() > 600);
    CHECK(t[0].slug == "zero");
    std::set<std::string> seen;
    for (const auto& th : t) {
        CHECK(seen.insert(th.slug).second);
        CHECK(!th.slug.empty() && th.slug.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") == std::string::npos);
    }
    CHECK(ui::theme_index("catppuccin-mocha") > 0);
    CHECK(ui::theme_index("gruvbox-dark") > 0);
    CHECK(ui::theme_index("dracula-plus") > 0);  // "Dracula+"
    CHECK(ui::theme_index("no-such-theme") == -1);
}

TEST("themes: every one reads back from zero.vibe as itself") {
    const auto& t = ui::themes();
    for (std::size_t i = 0; i < t.size(); ++i) {
        Settings::Report r;
        const Settings s = Settings::parse("look { theme " + t[i].slug + " }\n", Settings{}, &r);
        CHECK(r.ok && r.problems.empty());
        CHECK(s.theme() == static_cast<int>(i));
    }
}

TEST("themes: a palette keeps its depth and its text readable, dark or light") {
    for (int i = 0; i < static_cast<int>(ui::themes().size()); ++i) {
        const ui::Palette p = ui::palette_of(i);
        CHECK(p.dark == ui::themes()[static_cast<std::size_t>(i)].dark);
        // the grounds recede and the greys climb toward the text
        if (p.dark) CHECK(lum(p.surface0) >= lum(p.base) && lum(p.subtext0) > lum(p.surface1));
        else CHECK(lum(p.surface0) <= lum(p.base) && lum(p.subtext0) < lum(p.surface1));
        CHECK(p.base != p.text);
    }
    const ui::Palette latte = ui::palette_of(ui::theme_index("catppuccin-latte"));
    CHECK(!latte.dark && lum(latte.base) > 0.8);
    CHECK(ui::palette_of(0) == ui::palette_of(-1));  // zero's own, for anything unknown
}

TEST("themes: a cross-fade starts at the old palette and lands on the new") {
    const ui::Palette a = ui::palette_of(0), b = ui::palette_of(ui::theme_index("gruvbox-light"));
    CHECK(ui::blend(a, b, 0.f) == a);
    CHECK(ui::blend(a, b, 1.f) == b);
    const ui::Palette mid = ui::blend(a, b, 0.5f);
    CHECK(mid.base != a.base && mid.base != b.base);
}

TEST("themes: the accent follows the theme") {
    const ui::Palette g = ui::palette_of(ui::theme_index("gruvbox-dark"));
    CHECK(ui::accent_in(g, "blue").a == g.blue);
    CHECK(ui::accent_in(g, "mauve").a == g.mauve);
    CHECK(ui::accent_in(ui::palette_of(0), "mauve").a == 0xcba6f7);  // zero's own is Catppuccin's
}

TEST("themes: the file lists a few well-known themes, not 616 of them") {
    const std::string text = Settings{}.render();
    CHECK(text.find("# theme zero   (default)") != std::string::npos);
    CHECK(text.find("gruvbox-dark") != std::string::npos);
    CHECK(text.find("in all") != std::string::npos);
    CHECK(text.size() < 4000);
}
