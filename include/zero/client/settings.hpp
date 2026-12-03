#pragma once
// zero's settings: everything you can change from the ⚙ page of the panel.
//
// One table (options()) drives the page, the file and the code that reads a
// setting, so a new option is one row here plus whatever uses it. Saved as
// `key = value` lines in $XDG_CONFIG_HOME/zero/settings (~/.config/zero/
// settings), written on every change; unknown keys and values are ignored,
// so an old file never breaks a newer zero.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace zero::client {

struct Choice {
    const char* label;  // what the page shows
    const char* value;  // what the file stores
};
struct Option {
    const char* key;
    const char* label;
    const char* help;
    std::vector<Choice> choices;  // the first is the default
};

enum class Opt : int { mode, accent, prefix, bar, clock, mouse, notify, confirm, new_tab, shell, motion, wheel, count };

/// Every option, in the order the page shows them.
[[nodiscard]] const std::vector<Option>& options();

struct Settings {
    std::vector<int> pick = std::vector<int>(static_cast<std::size_t>(Opt::count), 0);

    [[nodiscard]] int get(Opt o) const { return pick[static_cast<std::size_t>(o)]; }
    void set(Opt o, int i);
    [[nodiscard]] std::string_view value(Opt o) const;

    [[nodiscard]] std::uint32_t accent() const;   // the main colour
    [[nodiscard]] std::uint32_t accent2() const;  // its gradient partner
    [[nodiscard]] char prefix() const;
    [[nodiscard]] bool fullscreen() const { return value(Opt::mode) == "fullscreen"; }
    [[nodiscard]] bool pinned() const { return fullscreen() || value(Opt::bar) == "bottom"; }
    [[nodiscard]] bool clock() const { return value(Opt::clock) == "on"; }
    [[nodiscard]] bool mouse() const { return value(Opt::mouse) == "zero"; }
    [[nodiscard]] bool notify() const { return value(Opt::notify) == "on"; }
    [[nodiscard]] std::string_view confirm() const { return value(Opt::confirm); }  // busy | always | never
    [[nodiscard]] bool new_tab_home() const { return value(Opt::new_tab) == "home"; }
    [[nodiscard]] bool motion() const { return value(Opt::motion) != "off"; }
    /// Inline, the wheel shows zero's own history view instead of lending the
    /// terminal the mouse for its scrollback.
    [[nodiscard]] bool wheel_zero() const { return value(Opt::wheel) == "zero"; }
    /// The shell new tabs run; empty: your login shell.
    [[nodiscard]] std::vector<std::string> shell_command() const;

    [[nodiscard]] static std::string path();
    [[nodiscard]] static Settings load();
    bool save() const;
};

}  // namespace zero::client
