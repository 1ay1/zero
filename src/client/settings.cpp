#include "zero/client/settings.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

namespace zero::client {

namespace {
/// The shells installed here (from /etc/shells), as choices.
std::vector<Choice> shell_choices() {
    static std::vector<std::string> keep;  // owns the strings the choices point at
    std::vector<Choice> out{{"your login shell", "login"}};
    std::ifstream f("/etc/shells");
    std::set<std::string> seen;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] != '/' || ::access(line.c_str(), X_OK) != 0) continue;
        const std::string name = line.substr(line.rfind('/') + 1);
        // real interactive shells only: not sh/rbash, not helpers like
        // git-shell, nologin or systemd-home-fallback-shell
        if (name == "sh" || name == "rbash" || name.find('-') != name.npos || name == "nologin" || !seen.insert(name).second)
            continue;
        keep.push_back(name);
    }
    for (const auto& n : keep) out.push_back({n.c_str(), n.c_str()});
    return out;
}
}  // namespace

const std::vector<Option>& options() {
    static const std::vector<Option> opts = {
        {"mode", "Mode",
         "inline: zero lives under your prompt, output goes to your terminal's own scrollback · "
         "fullscreen: zero takes the window (like tmux), the wheel scrolls each tab's history, "
         "and leaving gives your terminal back exactly as it was",
         {{"inline", "inline"}, {"fullscreen", "fullscreen"}}},
        {"accent", "Accent", "the colour of the bar's window pill, the current tab and the menu",
         {{"mauve", "mauve"}, {"blue", "blue"}, {"teal", "teal"}, {"green", "green"},
          {"peach", "peach"}, {"pink", "pink"}, {"red", "red"}, {"lavender", "lavender"}}},
        {"prefix", "Prefix key", "the key that starts every shortcut (press it alone to see them all)",
         {{"⌃B", "b"}, {"⌃A", "a"}, {"⌃G", "g"}, {"⌃T", "t"}, {"⌃]", "]"}}},
        {"bar", "Tab bar", "inline: right under your output, like a prompt · bottom: always on the last row",
         {{"inline", "inline"}, {"bottom", "bottom"}}},
        {"clock", "Clock", "a clock at the right end of the tab bar", {{"off", "off"}, {"on", "on"}}},
        {"mouse", "Mouse", "zero: the bar is clickable, drag selects · terminal: your terminal keeps the mouse, ⌃B opens the menu",
         {{"zero", "zero"}, {"terminal", "terminal"}}},
        {"notify", "Notifications", "desktop notifications for bells and long commands in tabs you're not looking at",
         {{"on", "on"}, {"off", "off"}}},
        {"confirm", "Closing a tab", "ask first: only when something is running in it, always, or never",
         {{"ask if busy", "busy"}, {"always ask", "always"}, {"never ask", "never"}}},
        {"new_tab", "New tabs open in", "the directory a new tab starts in",
         {{"this tab's folder", "here"}, {"home", "home"}}},
        {"shell", "Shell", "what new tabs and windows run (tabs already open keep theirs)", shell_choices()},
        {"motion", "Motion", "a short fade as the menu opens and as you zoom · off: everything appears at once",
         {{"on", "on"}, {"off", "off"}}},
        {"wheel", "Wheel (inline)",
         "terminal: the wheel scrolls your terminal's own scrollback (kitty: clicks keep working, see the README; "
         "elsewhere zero lends the terminal the mouse for a moment) · zero: zero shows the history over the screen, "
         "where clicks, selection, links and search all work",
         {{"terminal", "terminal"}, {"zero", "zero"}}},
    };
    return opts;
}

void Settings::set(Opt o, int i) {
    const auto& c = options()[static_cast<std::size_t>(o)].choices;
    const int n = static_cast<int>(c.size());
    pick[static_cast<std::size_t>(o)] = ((i % n) + n) % n;
}

std::string_view Settings::value(Opt o) const {
    return options()[static_cast<std::size_t>(o)].choices[static_cast<std::size_t>(get(o))].value;
}

namespace {
struct Accent {
    std::string_view name;
    std::uint32_t a, b;
};
// Catppuccin Mocha, each with the colour its gradient runs into
constexpr Accent kAccents[] = {
    {"mauve", 0xcba6f7, 0xf5c2e7},    {"blue", 0x89b4fa, 0x74c7ec}, {"teal", 0x94e2d5, 0xa6e3a1},
    {"green", 0xa6e3a1, 0x94e2d5},    {"peach", 0xfab387, 0xf9e2af}, {"pink", 0xf5c2e7, 0xcba6f7},
    {"red", 0xf38ba8, 0xeba0ac},      {"lavender", 0xb4befe, 0x89b4fa},
};
const Accent& accent_of(std::string_view v) {
    for (const auto& a : kAccents)
        if (a.name == v) return a;
    return kAccents[0];
}
}  // namespace

std::uint32_t Settings::accent() const { return accent_of(value(Opt::accent)).a; }
std::uint32_t Settings::accent2() const { return accent_of(value(Opt::accent)).b; }
char Settings::prefix() const { return value(Opt::prefix)[0]; }

std::vector<std::string> Settings::shell_command() const {
    if (value(Opt::shell) == "login") return {};
    std::ifstream f("/etc/shells");
    std::string line;
    while (std::getline(f, line))  // the full path of the chosen shell
        if (line.ends_with("/" + std::string(value(Opt::shell))) && ::access(line.c_str(), X_OK) == 0) return {line, "-l"};
    return {};
}

std::string Settings::path() {
    std::string dir;
    if (const char* x = std::getenv("XDG_CONFIG_HOME"); x && *x) dir = x;
    else if (const char* h = std::getenv("HOME"); h && *h) dir = std::string(h) + "/.config";
    else return {};
    return dir + "/zero/settings";
}

Settings Settings::load() {
    Settings s;
    std::ifstream in(path());
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        const auto eq = line.find('=');
        if (eq == line.npos) continue;
        const auto trim = [](std::string t) {
            t.erase(0, t.find_first_not_of(" \t"));
            t.erase(t.find_last_not_of(" \t\r") + 1);
            return t;
        };
        const std::string key = trim(line.substr(0, eq)), val = trim(line.substr(eq + 1));
        const auto& opts = options();
        for (std::size_t o = 0; o < opts.size(); ++o) {
            if (key != opts[o].key) continue;
            for (std::size_t c = 0; c < opts[o].choices.size(); ++c)
                if (val == opts[o].choices[c].value) s.pick[o] = static_cast<int>(c);
        }
    }
    return s;
}

bool Settings::save() const {
    const std::string p = path();
    if (p.empty()) return false;
    // mkdir -p the directory
    for (std::size_t i = 1; i < p.size(); ++i)
        if (p[i] == '/') ::mkdir(p.substr(0, i).c_str(), 0700);
    std::ostringstream out;
    out << "# zero settings: change them from the menu (⚡ → ✦ Settings), or here.\n";
    const auto& opts = options();
    for (std::size_t o = 0; o < opts.size(); ++o) {
        out << "# " << opts[o].label << ": ";
        for (std::size_t c = 0; c < opts[o].choices.size(); ++c) out << (c ? " | " : "") << opts[o].choices[c].value;
        out << "\n" << opts[o].key << " = " << value(static_cast<Opt>(o)) << "\n";
    }
    const std::string tmp = p + ".tmp";
    {
        std::ofstream f(tmp, std::ios::trunc);
        if (!f) return false;
        f << out.str();
        if (!f) return false;
    }
    return std::rename(tmp.c_str(), p.c_str()) == 0;  // atomic: never a half-written file
}

}  // namespace zero::client
