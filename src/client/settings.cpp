#include "zero/client/settings.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

#include <vibe.h>

#include "zero/core/paths.hpp"
#include "zero/sys/sys.hpp"
#include "zero/ui/theme.hpp"

namespace zero::client {

namespace {
namespace mp = maya::platform;

/// The shells installed here, by name and the command that starts one.
struct Shell { std::string name; std::vector<std::string> argv; };

std::vector<Shell> installed_shells() {
    std::vector<Shell> out;
    std::set<std::string> seen;
#if MAYA_OS_WINDOWS
    // What a Windows terminal offers: PowerShell (7, then the one Windows
    // ships), Command Prompt, the shells that come with Git and MSYS2,
    // Nushell, and WSL's default distribution.
    const auto add = [&](std::string name, std::vector<std::string> argv) {
        if (argv.empty() || argv[0].empty() || !seen.insert(name).second) return;
        out.push_back({std::move(name), std::move(argv)});
    };
    add("pwsh", {mp::find_program("pwsh.exe"), "-NoLogo"});
    add("powershell", {mp::find_program("powershell.exe"), "-NoLogo"});
    add("cmd", {mp::find_program("cmd.exe")});
    const auto var = [](const char* k) {
        const char* v = std::getenv(k);
        return std::string(v ? v : "");
    };
    for (const std::string& root : {var("ProgramFiles"), var("ProgramW6432"), mp::state_dir()}) {  // (%LOCALAPPDATA%, whatever your name is written in)
        if (root.empty()) continue;
        for (const char* sub : {"Git\\bin\\bash.exe", "Programs\\Git\\bin\\bash.exe"})
            if (const std::string p = sys::join(root, sub); mp::path_exists(p)) add("bash", {p, "--login", "-i"});
    }
    if (const std::string b = mp::find_program("bash.exe"); !b.empty()) {
        std::string low = b;  // (Windows writes it System32 and system32: that one, and the Store's, are WSL's)
        for (char& c : low) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
        if (!low.contains("\\system32\\") && !low.contains("\\windowsapps\\")) add("bash", {b, "--login", "-i"});
    }
    add("nu", {mp::find_program("nu.exe")});
    add("wsl", {mp::find_program("wsl.exe")});
#else
    std::ifstream f("/etc/shells");
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] != '/' || mp::find_program(line).empty()) continue;
        const std::string name = line.substr(line.rfind('/') + 1);
        // real interactive shells only: not sh/rbash, not helpers like
        // git-shell, nologin or systemd-home-fallback-shell
        if (name == "sh" || name == "rbash" || name.find('-') != name.npos || name == "nologin" || !seen.insert(name).second)
            continue;
        out.push_back({name, {line, "-l"}});
    }
#endif
    return out;
}

const std::vector<Shell>& shells() {
    static const std::vector<Shell> s = installed_shells();
    return s;
}

/// The shells installed here, as choices.
std::vector<Choice> shell_choices() {
    std::vector<Choice> out{{"your login shell", "login"}};
    for (const auto& s : shells()) out.push_back({s.name.c_str(), s.name.c_str()});  // (shells() lives for the program)
    return out;
}

}  // namespace

const std::vector<Section>& sections() {
    static const std::vector<Section> s = {
        {"general", "General", "General", "◆", "how zero runs, and the key that starts everything"},
        {"look", "Look", "Look", "◉", "the accent colour"},
        {"bar", "Tab bar", "Bar", "─", "where the tab bar sits and what it shows"},
        {"mouse", "Mouse & scrolling", "Mouse", "↕", "who holds the mouse, and what the wheel scrolls"},
        {"tabs", "Tabs", "Tabs", "◫", "what a new tab is, and closing one"},
        {"notify", "Notifications", "Notify", "!", "hearing from tabs you're not looking at"},
    };
    return s;
}

const std::vector<Option>& options() {
    static const std::vector<Option> opts = {
        {"general", "mode", "mode", "Mode",
         "inline: zero lives under your prompt, output goes to your terminal's own scrollback · "
         "fullscreen: zero fills your terminal screen (like tmux), and leaving gives your terminal back exactly as it was",
         {{"inline", "inline"}, {"fullscreen", "fullscreen"}}},
        {"general", "prefix", "prefix", "Prefix key", "the key that starts every shortcut (press it alone to see them all)",
         {{"⌃A", "a"}, {"⌃B", "b"}, {"⌃G", "g"}, {"⌃T", "t"}, {"⌃]", "]"}}},
        {"look", "accent", "accent", "Accent", "the colour of the bar's window pill, the current tab and the menu",
         {{"mauve", "mauve"}, {"blue", "blue"}, {"teal", "teal"}, {"green", "green"},
          {"peach", "peach"}, {"pink", "pink"}, {"red", "red"}, {"lavender", "lavender"}}},
        {"bar", "position", "bar", "Position", "inline: right under your output, like a prompt · bottom: always on the last row",
         {{"inline", "inline"}, {"bottom", "bottom"}}},
        {"mouse", "owner", "mouse", "Mouse",
         "auto: the bar answers the mouse any time; the wheel hands it to your terminal's own scrollback (natively, "
         "on any terminal) until you type, click back in or stop scrolling; shift+drag is your terminal's selection · "
         "terminal: your terminal keeps the mouse while zero is idle; zero takes it only while you use it (⌃A, the menu)",
         {{"auto", "auto"}, {"terminal", "terminal"}}},
        {"mouse", "wheel", "wheel", "Wheel (inline)",
         "terminal: your terminal's own scrollback scrolls, and a click or a key brings you back -- natively on "
         "every terminal · zero: zero draws the history over the screen, where selection, links and search work",
         {{"terminal", "terminal"}, {"zero", "zero"}}},
        {"mouse", "live_view", "live_view", "Live view (fullscreen)",
         "off: each terminal scrolls a tab's history on its own · on: terminals showing the same tab scroll "
         "together, like tmux -- scroll in one, or go back to live, and the others do too",
         {{"off", "off"}, {"on", "on"}}},
        {"tabs", "start_in", "new_tab", "New tabs open in", "the directory a new tab starts in",
         {{"this tab's folder", "here"}, {"home", "home"}}},
        {"tabs", "tab_pill", "tab_pill", "Tab names", "what a tab is called on the bar, in the map and in find: its folder (default), its program, or its terminal title · a name you set always wins",
         {{"folder", "folder"}, {"program", "program"}, {"title", "title"}}},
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
/// What a setting can be, for a message or the file: every value.
std::string choices_text(const Option& o) {
    std::string can;
    for (const auto& c : o.choices) can += (can.empty() ? "" : " | ") + std::string(c.value);
    return can;
}

/// A value as the file says it: a word, quoted where VIBE needs it.
std::string written(std::string_view v) { return v == "]" ? "\"]\"" : std::string(v); }

std::string config_dir() { return sys::config_dir(); }

/// The value as the file would hold it (a word: VIBE's unquoted strings
/// can't hold `{}[]#"` or spaces; of zero's values only ⌃]'s does: see written).
std::string word_of(const VibeValue* v) {
    if (!v) return {};
    switch (v->type) {
        case VIBE_TYPE_STRING: return v->as_string ? v->as_string : "";
        case VIBE_TYPE_BOOLEAN: return v->as_boolean ? "on" : "off";  // `notify true` reads as on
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
    for (const auto& s : shells())
        if (s.name == value(Opt::shell)) return s.argv;
    return {};
}

std::string Settings::path() {
    const std::string d = config_dir();
    return d.empty() ? std::string{} : sys::join(d, "zero.vibe");
}

std::uint64_t config_stamp() {
    // (mtime can stand still within a tick, and a rewrite can keep the size:
    // the bytes say -- all of them, so the hash alone is the stamp)
    const auto file = sys::read_file(Settings::path());
    if (!file) return 0;
    const std::string& text = *file;
    std::uint64_t h = 1469598103934665603ull;
    for (const unsigned char ch : text) h = (h ^ ch) * 1099511628211ull;
    return h ^ (text.size() << 1) ^ 1;  // (never 0: 0 is "no file")
}

Settings Settings::parse(std::string_view text, const Settings& base, Report* report) {
    Report local;
    Report& r = report ? *report : local;
    r = {};
    VibeError err{};
    std::string buf(text);
    // (⌃] as zero once wrote it, bare: a bracket to VIBE, and the whole file unreadable)
    if (const auto at = buf.find("prefix ]"); at != buf.npos) buf.replace(at, 8, "prefix \"]\"");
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
                // settings zero no longer has: an older file may still say them
                static constexpr std::string_view retired[] = {"look.motion", "look.theme", "bar.clock"};
                if (o == opts.end() && std::ranges::find(retired, sec + "." + key) != std::end(retired)) continue;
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
    if (const auto text = sys::read_file(p)) return parse(*text, Settings{}, &r);
    // the first time: the old file, carried over (and kept, renamed)
    const std::string old = sys::join(config_dir(), "settings");
    const auto legacy = sys::read_file(old);
    if (!legacy) return {};
    Settings s = parse_legacy(*legacy);
    if (s.save()) sys::rename_file(old, old + ".old");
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
            else out << "  " << opts[o].key << " " << written(value(static_cast<Opt>(o))) << "\n";
        }
        if (any) out << "}\n";
    }
    return out.str();
}

bool Settings::save() const {
    std::string p = path();
    if (p.empty()) return false;
#if !MAYA_OS_WINDOWS
    // a link (a dotfiles folder's) stays one: the file it leads to is written
    std::error_code ec;
    if (const auto real = std::filesystem::canonical(p, ec); !ec) p = real.string();
#endif
    // a file of yours that zero can't read all of (a typo, a shell another
    // machine has) isn't lost to a click: it's kept beside
    if (const auto was = sys::read_file(p)) {
        Report r;
        (void)parse(*was, Settings{}, &r);
        if (!r.problems.empty() && !sys::write_private(p + ".broken", *was)) return false;
    }
    return sys::write_private(p, render());  // atomic: never a half-written file
}

}  // namespace zero::client
