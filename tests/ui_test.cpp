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
