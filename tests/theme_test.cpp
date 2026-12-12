#include "zero/ui/theme.hpp"
#include "zt.hpp"

using namespace zero;

TEST("palette: zero's own is Catppuccin Mocha, and what the UI starts with") {
    const ui::Palette p = ui::zero_palette();
    CHECK(p.dark);
    CHECK(p.base == 0x1e1e2e && p.text == 0xcdd6f4);
    CHECK(ui::pal() == p);
}

TEST("palette: the accent picks from it") {
    const ui::Palette p = ui::zero_palette();
    CHECK(ui::accent_in(p, "mauve").a == 0xcba6f7);
    CHECK(ui::accent_in(p, "blue").a == p.blue);
    CHECK(ui::accent_in(p, "no-such").a == p.mauve);  // unknown: mauve
}

TEST("palette: mix runs from one colour to the other") {
    CHECK(ui::mix(0x000000, 0xffffff, 0.f) == 0x000000);
    CHECK(ui::mix(0x000000, 0xffffff, 1.f) == 0xffffff);
    CHECK(ui::mix(0x000000, 0xfefefe, 0.5f) == 0x7f7f7f);
}
