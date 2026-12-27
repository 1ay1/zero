#include "zero/client/settings.hpp"
#include "zero/core/paths.hpp"  // (MAYA_OS_WINDOWS)
#include "zero/core/shells.hpp"
#include "zt.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#if !MAYA_OS_WINDOWS
#include <unistd.h>
#endif

using namespace zero::client;

TEST("config: every shell offered here starts that shell, and reads back from the file") {
    const auto& choices = options()[static_cast<std::size_t>(Opt::shell)].choices;
    CHECK(!choices.empty() && std::string_view(choices.front().value) == "login");
    CHECK(Settings{}.shell_command().empty());  // login: the server's own default shell
    for (int i = 1; i < static_cast<int>(choices.size()); ++i) {
        Settings s;
        s.set(Opt::shell, i);
        const auto argv = s.shell_command();
        CHECK(!argv.empty() && !argv.front().empty());       // a program, found
#if MAYA_OS_WINDOWS  // (zero's own list here; /etc/shells may hold anything, tmux included)
        CHECK(zero::is_shell_name(std::string_view(argv.front()).substr(argv.front().find_last_of("/\\") + 1)));
#endif
        Settings::Report r;
        const Settings back = Settings::parse(s.render(), Settings{}, &r);
        CHECK(r.ok && r.problems.empty());
        CHECK(back.value(Opt::shell) == s.value(Opt::shell));
        CHECK(back.shell_command() == argv);
    }
}

TEST("config: a shell this machine doesn't have is named, and new tabs keep the login shell") {
    Settings::Report r;
    const Settings s = Settings::parse("tabs { shell no-such-shell }\n", Settings{}, &r);
    CHECK(r.ok && r.problems.size() == 1);
    CHECK(s.value(Opt::shell) == "login");
    CHECK(s.shell_command().empty());
}

TEST("shells: every shell zero offers, on every OS, reads as a shell") {
    for (const char* n : {"bash", "zsh", "fish", "nu", "pwsh", "pwsh.exe", "PowerShell.EXE", "cmd", "wsl", "-zsh", ""})
        CHECK(zero::is_shell_name(n));
    for (const char* n : {"vim", "htop", "python.exe", "bashtop", ".exe"}) CHECK(!zero::is_shell_name(n));
}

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

TEST("config: every choice of every setting reads back from the file") {
    for (int o = 0; o < static_cast<int>(Opt::count); ++o)
        for (int i = 0; i < static_cast<int>(options()[static_cast<std::size_t>(o)].choices.size()); ++i) {
            Settings s;
            s.set(static_cast<Opt>(o), i);
            Settings::Report r;
            const Settings back = Settings::parse(s.render(), Settings{}, &r);
            CHECK(r.ok && r.problems.empty());
            CHECK(back.get(static_cast<Opt>(o)) == i);
        }
    Settings::Report r;  // (⌃] as zero once wrote it)
    CHECK(Settings::parse("general {\n  prefix ]\n}\nlook { accent teal }\n", Settings{}, &r).prefix() == ']');
    CHECK(r.ok && r.problems.empty());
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

#if !MAYA_OS_WINDOWS
TEST("config: saving goes through a link, and keeps a file it couldn't read all of") {
    namespace fs = std::filesystem;
    const char* had = std::getenv("XDG_CONFIG_HOME");
    const std::string before = had ? had : "";
    const fs::path dir = fs::temp_directory_path() / ("zero-config-" + std::to_string(::getpid()));
    fs::create_directories(dir / "zero");
    fs::create_directories(dir / "dotfiles");
    ::setenv("XDG_CONFIG_HOME", dir.c_str(), 1);
    const std::string typo = "look { accent blue\n";
    std::ofstream(dir / "dotfiles" / "zero.vibe") << typo;
    fs::create_symlink(dir / "dotfiles" / "zero.vibe", dir / "zero" / "zero.vibe");
    Settings s;
    s.set(Opt::accent, 2);
    CHECK(s.save());
    CHECK(fs::is_symlink(dir / "zero" / "zero.vibe"));
    CHECK(Settings::load().value(Opt::accent) == "teal");
    std::ifstream kept(dir / "dotfiles" / "zero.vibe.broken");
    CHECK(std::string(std::istreambuf_iterator<char>(kept), {}) == typo);
    kept.close();
    const std::string other = "tabs { shell no-such-shell }\n";  // (another machine's, by dotfiles)
    std::ofstream(dir / "dotfiles" / "zero.vibe") << other;
    CHECK(s.save());
    kept.open(dir / "dotfiles" / "zero.vibe.broken");
    CHECK(std::string(std::istreambuf_iterator<char>(kept), {}) == other);
    if (had) ::setenv("XDG_CONFIG_HOME", before.c_str(), 1);
    else ::unsetenv("XDG_CONFIG_HOME");
    fs::remove_all(dir);
}
#endif
