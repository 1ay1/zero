#include "zero/client/settings.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

#include <vibe.h>

#include "zero/ui/theme.hpp"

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

/// Every theme, as choices: zero's own, then maya's, by name.
std::vector<Choice> theme_choices() {
    std::vector<Choice> out;
    for (const auto& t : ui::themes()) out.push_back({t.name.c_str(), t.slug.c_str()});
    return out;
}
}  // namespace

const std::vector<Section>& sections() {
    static const std::vector<Section> s = {
        {"general", "General", "General", "⚙", "how zero runs, and the key that starts everything"},
        {"look", "Look", "Look", "◐", "colours and motion"},
        {"bar", "Tab bar", "Bar", "▭", "where the tab bar sits and what it shows"},
        {"mouse", "Mouse & scrolling", "Mouse", "◎", "who holds the mouse, and what the wheel scrolls"},
        {"tabs", "Tabs", "Tabs", "⊞", "what a new tab is, and closing one"},
        {"notify", "Notifications", "Notify", "◔", "hearing from tabs you're not looking at"},
    };
    return s;
}

const std::vector<Option>& options() {
    static const std::vector<Option> opts = {
        {"general", "mode", "mode", "Mode",
         "inline: zero lives under your prompt, output goes to your terminal's own scrollback · "
         "fullscreen: zero takes the window (like tmux), and leaving gives your terminal back exactly as it was",
         {{"inline", "inline"}, {"fullscreen", "fullscreen"}}},
        {"general", "prefix", "prefix", "Prefix key", "the key that starts every shortcut (press it alone to see them all)",
         {{"⌃B", "b"}, {"⌃A", "a"}, {"⌃G", "g"}, {"⌃T", "t"}, {"⌃]", "]"}}},
        {"look", "theme", "theme", "Theme",
         "zero's colours: its own (Catppuccin Mocha), or any of the 615 schemes maya ships -- ↵ opens the gallery, "
         "where each one previews live as you pass it",
         theme_choices()},
        {"look", "accent", "accent", "Accent", "the colour of the bar's window pill, the current tab and the menu, from the theme",
         {{"mauve", "mauve"}, {"blue", "blue"}, {"teal", "teal"}, {"green", "green"},
          {"peach", "peach"}, {"pink", "pink"}, {"red", "red"}, {"lavender", "lavender"}}},
        {"look", "motion", "motion", "Motion", "a short fade as the menu opens and as you zoom · off: everything appears at once",
         {{"on", "on"}, {"off", "off"}}},
        {"bar", "position", "bar", "Position", "inline: right under your output, like a prompt · bottom: always on the last row",
         {{"inline", "inline"}, {"bottom", "bottom"}}},
        {"bar", "clock", "clock", "Clock", "a clock at the right end of the tab bar", {{"off", "off"}, {"on", "on"}}},
        {"mouse", "owner", "mouse", "Mouse",
         "auto: the bar answers the mouse any time; the wheel hands it to your terminal's own scrollback (natively, "
         "on any terminal) until you type, click back in or stop scrolling; shift+drag is your terminal's selection · "
         "terminal: your terminal keeps the mouse while zero is idle; zero takes it only while you use it (⌃B, the menu)",
         {{"auto", "auto"}, {"terminal", "terminal"}}},
        {"mouse", "wheel", "wheel", "Wheel (inline)",
         "terminal: your terminal's own scrollback scrolls, and a click or a key brings you back -- natively on "
         "every terminal · zero: zero draws the history over the screen, where selection, links and search work",
         {{"terminal", "terminal"}, {"zero", "zero"}}},
        {"tabs", "start_in", "new_tab", "New tabs open in", "the directory a new tab starts in",
         {{"this tab's folder", "here"}, {"home", "home"}}},
        {"tabs", "shell", "shell", "Shell", "what new tabs and windows run (tabs already open keep theirs)", shell_choices()},
        {"tabs", "confirm_close", "confirm", "Closing a tab", "when closing a tab asks first",
         {{"when busy", "busy"}, {"always", "always"}, {"never", "never"}}},
        {"notify", "desktop", "notify", "Notifications",
         "desktop notifications for bells and long commands in tabs you're not looking at",
         {{"on", "on"}, {"off", "off"}}},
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
/// What a setting can be, for a message or the file: every value, or for a
/// long list (the themes), some well-known ones and where to see them all.
std::string choices_text(const Option& o) {
    std::string can;
    const std::size_t n = o.choices.size();
    if (n <= 8) {
        for (const auto& c : o.choices) can += (can.empty() ? "" : " | ") + std::string(c.value);
        return can;
    }
    static constexpr std::string_view known[] = {"zero", "catppuccin-latte", "dracula", "gruvbox-dark", "nord", "tokyonight", "rose-pine"};
    for (const auto k : known)
        if (std::ranges::any_of(o.choices, [&](const Choice& c) { return k == c.value; })) can += (can.empty() ? "" : " | ") + std::string(k);
    return can + " | ... (" + std::to_string(n) + " in all: ◆ Settings shows them)";
}

std::string config_dir() {
    if (const char* x = std::getenv("XDG_CONFIG_HOME"); x && *x) return std::string(x) + "/zero";
    if (const char* h = std::getenv("HOME"); h && *h) return std::string(h) + "/.config/zero";
    return {};
}

std::string read_file(const std::string& p, bool& ok) {
    std::ifstream in(p, std::ios::binary);
    ok = static_cast<bool>(in);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

/// The value as the file would hold it (a word: VIBE's unquoted strings
/// can't hold `{}[]#"` or spaces; zero's values never do).
std::string word_of(const VibeValue* v) {
    if (!v) return {};
    switch (v->type) {
        case VIBE_TYPE_STRING: return v->as_string ? v->as_string : "";
        case VIBE_TYPE_BOOLEAN: return v->as_boolean ? "on" : "off";  // `clock true` reads as on
        case VIBE_TYPE_INTEGER: return std::to_string(v->as_integer);
        default: return {};
    }
}

/// The old `key = value` file (zero before VIBE): read once, then replaced.
Settings parse_legacy(std::string_view text) {
    Settings s;
    std::istringstream in{std::string(text)};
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
        // (the old file saved every value, defaults too; the wheel's default
        // changed meanwhile, so what it says there was never a choice -- nor
        // the mouse's, which gained "auto")
        if (key == "wheel" || key == "mouse") continue;
        const auto& opts = options();
        for (std::size_t o = 0; o < opts.size(); ++o)
            if (key == opts[o].legacy)
                for (std::size_t c = 0; c < opts[o].choices.size(); ++c)
                    if (val == opts[o].choices[c].value) s.pick[o] = static_cast<int>(c);
    }
    return s;
}
}  // namespace

std::uint32_t Settings::accent() const { return ui::accent_in(ui::pal(), value(Opt::accent)).a; }
std::uint32_t Settings::accent2() const { return ui::accent_in(ui::pal(), value(Opt::accent)).b; }

std::vector<std::string> Settings::shell_command() const {
    if (value(Opt::shell) == "login") return {};
    std::ifstream f("/etc/shells");
    std::string line;
    while (std::getline(f, line))  // the full path of the chosen shell
        if (line.ends_with("/" + std::string(value(Opt::shell))) && ::access(line.c_str(), X_OK) == 0) return {line, "-l"};
    return {};
}

std::string Settings::path() {
    const std::string d = config_dir();
    return d.empty() ? std::string{} : d + "/zero.vibe";
}

std::uint64_t config_stamp() {
    struct stat st{};
    if (::stat(Settings::path().c_str(), &st) != 0) return 0;
    // (mtime can stand still within a tick, and a rewrite can keep the size: the bytes say)
    bool ok = false;
    const std::string text = read_file(Settings::path(), ok);
    std::uint64_t h = 1469598103934665603ull;
    for (const unsigned char ch : text) h = (h ^ ch) * 1099511628211ull;
#if defined(__APPLE__)
    const timespec mt = st.st_mtimespec;
#else
    const timespec mt = st.st_mtim;
#endif
    return h ^ (static_cast<std::uint64_t>(mt.tv_sec) * 1'000'000'000ull + static_cast<std::uint64_t>(mt.tv_nsec));
}

Settings Settings::parse(std::string_view text, const Settings& base, Report* report) {
    Report local;
    Report& r = report ? *report : local;
    r = {};
    VibeError err{};
    const std::string buf(text);
    VibeValue* root = vibe_parse(buf.data(), buf.size(), &err);
    if (!root) {
        r.ok = false;
        r.problems.push_back("line " + std::to_string(err.line) + ": " + (err.message ? err.message : "doesn't parse"));
        vibe_error_free(&err);
        return base;  // the last good settings stay
    }
    Settings s = base;
    // A file from before defaults were written commented out pinned every
    // value -- the mouse's then-default included, which was never a choice.
    const bool pinned_all = text.find("# zero -- settings. Every change") != std::string_view::npos;
    const auto& opts = options();
    // every key read, every key known: a typo is named, not silently ignored
    if (root->type == VIBE_TYPE_OBJECT) {
        VibeObject* top = root->as_object;
        for (std::size_t i = 0; i < top->count; ++i) {
            const std::string sec = top->entries[i].key;
            VibeValue* blk = top->entries[i].value;
            const bool known_sec = std::ranges::any_of(sections(), [&](const Section& x) { return sec == x.key; });
            if (!known_sec || blk->type != VIBE_TYPE_OBJECT) {
                r.problems.push_back(sec + (known_sec ? ": should be a block { ... }" : ": no such section"));
                continue;
            }
            for (std::size_t j = 0; j < blk->as_object->count; ++j) {
                const std::string key = blk->as_object->entries[j].key;
                const std::string val = word_of(blk->as_object->entries[j].value);
                const auto o = std::ranges::find_if(opts, [&](const Option& x) { return sec == x.section && key == x.key; });
                if (o == opts.end()) {
                    r.problems.push_back(sec + "." + key + ": no such setting");
                    continue;
                }
                // (an older file's "zero": what auto does now)
                const std::string v = sec == "mouse" && key == "owner" && val == "zero" ? std::string("auto") : val;
                const auto c = std::ranges::find_if(o->choices, [&](const Choice& x) { return v == x.value; });
                if (c == o->choices.end()) {
                    r.problems.push_back(sec + "." + key + ": '" + val + "' isn't one of " + choices_text(*o));
                    continue;
                }
                if (pinned_all && sec == "mouse") continue;  // (see pinned_all)
                s.pick[static_cast<std::size_t>(o - opts.begin())] = static_cast<int>(c - o->choices.begin());
            }
        }
    }
    vibe_value_free(root);
    return s;
}

Settings Settings::load(Report* report) {
    Report local;
    Report& r = report ? *report : local;
    r = {};
    const std::string p = path();
    if (p.empty()) return {};
    bool ok = false;
    const std::string text = read_file(p, ok);
    if (ok) return parse(text, Settings{}, &r);
    // the first time: the old file, carried over (and kept, renamed)
    const std::string old = config_dir() + "/settings";
    const std::string legacy = read_file(old, ok);
    if (!ok) return {};
    Settings s = parse_legacy(legacy);
    if (s.save()) std::rename(old.c_str(), (old + ".old").c_str());
    return s;
}

std::string Settings::render() const {
    std::ostringstream out;
    out << "# zero's settings. Every change in ◆ Settings is written here, and\n"
           "# what you write here is applied as soon as you save (no restart).\n"
           "# A commented-out value is the default. The format is VIBE: https://github.com/1ay1/vibe\n";
    const auto& opts = options();
    for (const auto& sec : sections()) {
        bool any = false;
        for (std::size_t o = 0; o < opts.size(); ++o) {
            if (std::string_view(opts[o].section) != sec.key) continue;
            if (!any) out << "\n" << sec.key << " {\n";
            any = true;
            out << "  # " << opts[o].label << ": " << choices_text(opts[o]) << "\n";
            // a default is written commented out: it isn't your choice, and if
            // zero's default changes, you get the new one -- only what you
            // picked is pinned
            if (get(static_cast<Opt>(o)) == 0) out << "  # " << opts[o].key << " " << value(static_cast<Opt>(o)) << "   (default)\n";
            else out << "  " << opts[o].key << " " << value(static_cast<Opt>(o)) << "\n";
        }
        if (any) out << "}\n";
    }
    return out.str();
}

bool Settings::save() const {
    const std::string p = path();
    if (p.empty()) return false;
    for (std::size_t i = 1; i < p.size(); ++i)  // mkdir -p
        if (p[i] == '/') ::mkdir(p.substr(0, i).c_str(), 0700);
    const std::string tmp = p + ".tmp";
    {
        std::ofstream f(tmp, std::ios::trunc);
        if (!f) return false;
        f << render();
        if (!f) return false;
    }
    return std::rename(tmp.c_str(), p.c_str()) == 0;  // atomic: never a half-written file
}

}  // namespace zero::client
