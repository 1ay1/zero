#include "zero/client/settings.hpp"
#include "zt.hpp"

using namespace zero::client;

TEST("config: VIBE in, settings out; what isn't said keeps its default") {
    Settings::Report r;
    const Settings s = Settings::parse("look {\n  accent teal   # a comment\n}\nbar { position bottom }\ntabs { tab_pill program }\n", Settings{}, &r);
    CHECK(r.ok && r.problems.empty());
    CHECK(s.value(Opt::accent) == "teal");
    CHECK(s.value(Opt::bar) == "bottom");
    CHECK(s.value(Opt::tab_pill) == "program");
    CHECK(Settings{}.value(Opt::tab_pill) == "folder");
    CHECK(s.value(Opt::mode) == "inline");  // default
}

TEST("config: a typo is named, the rest still applies") {
    Settings::Report r;
    const Settings s = Settings::parse("look { accent pinkk }\nlooks { x y }\nbar { colck on position bottom }\n", Settings{}, &r);
    CHECK(r.ok);
    CHECK(r.problems.size() == 3);
    CHECK(s.value(Opt::bar) == "bottom");      // the good line applied
    CHECK(s.value(Opt::accent) == "mauve");    // the bad value didn't
    bool named = false;
    for (const auto& p : r.problems) named = named || p.find("pinkk") != std::string::npos;
    CHECK(named);
}

TEST("config: a file that doesn't parse keeps the last good settings") {
    Settings base;
    base.set(Opt::accent, 3);
    Settings::Report r;
    const Settings s = Settings::parse("look { accent blue\n", base, &r);  // unclosed
    CHECK(!r.ok);
    CHECK(!r.problems.empty() && r.problems.front().starts_with("line "));
    CHECK(s.get(Opt::accent) == 3);
}

TEST("config: what zero writes, zero reads back the same") {
    Settings s;
    for (int o = 0; o < static_cast<int>(Opt::count); ++o) s.set(static_cast<Opt>(o), 1);
    const std::string text = s.render();
    Settings::Report r;
    const Settings back = Settings::parse(text, Settings{}, &r);
    CHECK(r.ok && r.problems.empty());
    for (int o = 0; o < static_cast<int>(Opt::count); ++o) CHECK(back.get(static_cast<Opt>(o)) == s.get(static_cast<Opt>(o)));
    CHECK(text.find("# Accent: mauve | blue") != std::string::npos);  // it says what each can be
}

TEST("config: a default isn't pinned -- written commented out, it follows zero's default") {
    Settings s;
    s.set(Opt::accent, 2);  // a choice
    const std::string text = s.render();
    CHECK(text.find("\n  accent teal\n") != std::string::npos);
    CHECK(text.find("\n  # wheel terminal   (default)\n") != std::string::npos);
    CHECK(text.find("\n  wheel ") == std::string::npos);
}

TEST("config: a file from before defaults were marked keeps its choices, not its pinned mouse") {
    Settings::Report r;
    const Settings s = Settings::parse("# zero -- settings. Every change in ◆ Settings is written here, and\n"
                                       "look { accent teal }\nmouse { owner zero wheel zero }\n", Settings{}, &r);
    CHECK(s.value(Opt::accent) == "teal");
    CHECK(s.mouse() && !s.wheel_zero());
}

TEST("config: an older file's mouse 'zero' is what auto does now -- no error") {
    Settings::Report r;
    const Settings s = Settings::parse("mouse { owner zero }\n", Settings{}, &r);
    CHECK(r.ok && r.problems.empty());
    CHECK(s.value(Opt::mouse) == "auto" && s.mouse());
    CHECK(!Settings::parse("mouse { owner terminal }\n", Settings{}, &r).mouse());
}

TEST("config: booleans read as on / off") {
    Settings::Report r;
    const Settings s = Settings::parse("notify { desktop false }\n", Settings{}, &r);
    CHECK(r.problems.empty() && s.value(Opt::notify) == "off");
}

TEST("config: settings zero no longer has are skipped quietly") {
    Settings::Report r;
    const Settings s = Settings::parse("look { theme gruvbox-dark motion off accent teal }\nbar { clock on }\n", Settings{}, &r);
    CHECK(r.ok && r.problems.empty());
    CHECK(s.value(Opt::accent) == "teal");
}
