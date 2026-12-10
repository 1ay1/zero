#pragma once
// zero's settings: everything you can change from the ◆ Settings page.
//
// One table (options()) drives the page, the file, find, and the code that
// reads a setting, so a new option is one row here plus whatever uses it.
//
// The file is VIBE (github.com/1ay1/vibe): $XDG_CONFIG_HOME/zero/zero.vibe,
// one named block per section, every value a word --
//
//     look {
//       theme gruvbox-dark  # zero, or any of maya's schemes
//       accent mauve        # mauve | blue | teal | ...
//       motion on
//     }
//
// The page writes it on every change (comments included: each setting says
// what it does and what it can be), and zero reads it again whenever you
// save it from an editor -- applied live, no restart. A mistake never costs
// your settings: a file that doesn't parse keeps the last good ones and
// says where it broke; an unknown key or value is named and skipped.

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
    const char* section;  // the file's block: look, bar, mouse, ...
    const char* key;      // its key in there
    const char* legacy;   // the old `key = value` file's name for it
    const char* label;
    const char* help;
    std::vector<Choice> choices;  // the first is the default
};

// In the page's order: grouped by section.
enum class Opt : int { mode, prefix, theme, accent, motion, bar, clock, mouse, wheel, new_tab, tab_pill, shell, confirm, notify, count };

/// Every option, in the order the page shows them.
[[nodiscard]] const std::vector<Option>& options();
/// The sections, in order, with what each is about (the page's headers).
struct Section {
    const char* key;
    const char* title;
    const char* short_title;  // for a narrow page's tab row
    const char* icon;
    const char* about;        // what's in it, in a few words
};
[[nodiscard]] const std::vector<Section>& sections();

struct Settings {
    std::vector<int> pick = std::vector<int>(static_cast<std::size_t>(Opt::count), 0);

    [[nodiscard]] int get(Opt o) const { return pick[static_cast<std::size_t>(o)]; }
    void set(Opt o, int i);
    [[nodiscard]] std::string_view value(Opt o) const;

    // what the rest of zero asks
    [[nodiscard]] bool fullscreen() const { return value(Opt::mode) == "fullscreen"; }
    [[nodiscard]] std::uint32_t accent() const;   // in the live palette (ui::pal())
    [[nodiscard]] std::uint32_t accent2() const;  // the gradient's other end
    [[nodiscard]] int theme() const { return get(Opt::theme); }  // an index into ui::themes()
    [[nodiscard]] char prefix() const { return value(Opt::prefix)[0]; }
    [[nodiscard]] bool pinned() const { return value(Opt::bar) == "bottom"; }
    [[nodiscard]] bool clock() const { return value(Opt::clock) == "on"; }
    /// Inline, zero holds the mouse (the bar answers it any time; the wheel
    /// hands it to the terminal's scrollback). False: the terminal keeps it
    /// while zero is idle, and zero takes it only while it's used.
    [[nodiscard]] bool mouse() const { return value(Opt::mouse) != "terminal"; }
    [[nodiscard]] bool notify() const { return value(Opt::notify) == "on"; }
    [[nodiscard]] std::string_view confirm() const { return value(Opt::confirm); }  // busy | always | never
    [[nodiscard]] bool new_tab_home() const { return value(Opt::new_tab) == "home"; }
    [[nodiscard]] std::string_view tab_pill() const { return value(Opt::tab_pill); }  // folder | program | title
    [[nodiscard]] bool motion() const { return value(Opt::motion) != "off"; }
    /// Inline, the wheel shows zero's own history view instead of the
    /// terminal's native scrollback.
    [[nodiscard]] bool wheel_zero() const { return value(Opt::wheel) == "zero"; }
    /// The shell new tabs run; empty: your login shell.
    [[nodiscard]] std::vector<std::string> shell_command() const;

    /// $XDG_CONFIG_HOME/zero/zero.vibe (~/.config/zero/zero.vibe)
    [[nodiscard]] static std::string path();
    /// What happened reading it: problems are one line each ("line 4: ...",
    /// "look.colour: no such setting"); ok false = it didn't parse at all.
    struct Report {
        bool ok = true;
        std::vector<std::string> problems;
    };
    /// Read the file (or, the first time, the old `settings` file, which is
    /// then written out as zero.vibe). Defaults where it says nothing.
    [[nodiscard]] static Settings load(Report* report = nullptr);
    /// Read `text` as zero.vibe would be read, over `base` (what isn't said keeps base's).
    [[nodiscard]] static Settings parse(std::string_view text, const Settings& base, Report* report);
    /// The file's text for these settings (comments and all).
    [[nodiscard]] std::string render() const;
    bool save() const;
};

/// The file's identity right now (mtime and size; 0 if it isn't there):
/// when it changes, someone saved it -- read it again.
[[nodiscard]] std::uint64_t config_stamp();

}  // namespace zero::client
