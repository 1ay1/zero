// zero_shot: a screenshot of the real zero, as HTML, for the website.
//
// Drives the zero binary in a pty (its own socket and HOME: never your
// zero), plays a script of keys and pauses, folds everything it printed into
// a toe screen -- the same emulator zero is built on -- and writes the screen
// as an HTML <pre> of coloured spans. The site's pictures are zero itself,
// not mock-ups.
//
//   zero_shot <zero> <cols> <rows> <script> > shot.html
//
// The script, a line each:
//   wait <ms>         let it run
//   type <text>       send text; \r \n \t \e \xNN and \\ are escapes
//   prefix <key>      the prefix (Ctrl+B) then <key>
//   sh <command>      run a shell command in the shot's HOME first (setup)
//   size <cols> <rows>
//   window <name>     the window's name (default: work)
//   history <n>       include up to n lines of scrollback above the screen
//   before <command>  run in the terminal before zero starts (your own output, above it)
//   snap <label>      print the screen now, too (ZERO_SHOT_TEXT=1: as text)
//   # comment
//
// ZERO_SHOT_TEXT=1 prints plain text instead of HTML -- for reading what
// zero shows (a review, a diff), not for the website.

#include <pty.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <poll.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <toe/term/paint.hpp>
#include <toe/term/update.hpp>

namespace {

using namespace std::chrono;

std::string unescape(std::string_view s) {
    std::string o;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '\\' || i + 1 == s.size()) {
            o += s[i];
            continue;
        }
        const char c = s[++i];
        if (c == 'r') o += '\r';
        else if (c == 'n') o += '\n';
        else if (c == 't') o += '\t';
        else if (c == 'e') o += '\x1b';
        else if (c == 'x' && i + 2 < s.size()) {
            o += static_cast<char>(std::stoi(std::string(s.substr(i + 1, 2)), nullptr, 16));
            i += 2;
        } else o += c;
    }
    return o;
}

// Catppuccin Mocha for the 16 colours and the defaults: what the site wears.
constexpr toe::Rgb kAnsi[16] = {{0x45, 0x47, 0x5a}, {0xf3, 0x8b, 0xa8}, {0xa6, 0xe3, 0xa1}, {0xf9, 0xe2, 0xaf},
                                {0x89, 0xb4, 0xfa}, {0xf5, 0xc2, 0xe7}, {0x94, 0xe2, 0xd5}, {0xba, 0xc2, 0xde},
                                {0x58, 0x5b, 0x70}, {0xf3, 0x8b, 0xa8}, {0xa6, 0xe3, 0xa1}, {0xf9, 0xe2, 0xaf},
                                {0x89, 0xb4, 0xfa}, {0xf5, 0xc2, 0xe7}, {0x94, 0xe2, 0xd5}, {0xa6, 0xad, 0xc8}};
constexpr toe::Rgb kFg{0xcd, 0xd6, 0xf4}, kBg{0x1e, 0x1e, 0x2e};

std::string hex(toe::Rgb c) {
    char b[8];
    std::snprintf(b, sizeof b, "#%02x%02x%02x", c.r, c.g, c.b);
    return b;
}

void escape_html(std::string& o, std::string_view s) {
    for (const char c : s) {
        if (c == '<') o += "&lt;";
        else if (c == '>') o += "&gt;";
        else if (c == '&') o += "&amp;";
        else o += c;
    }
}

std::string html(const toe::term::Model& m, int history) {
    using toe::term::Attr;
    const auto& s = m.screen;
    toe::term::Palette pal;
    for (int i = 0; i < 16; ++i) pal.set_index(static_cast<std::uint8_t>(i), kAnsi[i]);
    pal.set_default_fg(kFg);
    pal.set_default_bg(kBg);
    std::string o = "<pre class=\"term\" style=\"--cols:" + std::to_string(s.size().cols) + "\">";
    const auto cur = s.cursor();
    const std::int64_t top = s.viewport_to_abs(0);
    for (std::int64_t a = std::max<std::int64_t>(0, top - history); a < top + s.size().rows; ++a) {
        const int r = static_cast<int>(a - top);  // (< 0: scrollback)
        const auto row = s.abs_row_cells(a);
        std::string open;  // the span in effect
        for (int c = 0; c < static_cast<int>(row.size()); ++c) {
            const auto& cell = row[static_cast<std::size_t>(c)];
            if (cell.spacer()) continue;
            const auto& p = cell.pen;
            toe::Rgb fg = pal.resolve(p.fg, true), bg = pal.resolve(p.bg, false);
            if (toe::term::has(p.attr, Attr::Reverse)) std::swap(fg, bg);
            const bool cursor_here = r >= 0 && s.cursor_shown() && r == cur.row.v && c == cur.col.v;
            if (cursor_here) std::swap(fg, bg);
            std::string style;
            if (fg != kFg) style += "color:" + hex(fg) + ";";
            if (bg != kBg) style += "background:" + hex(bg) + ";";
            if (toe::term::has(p.attr, Attr::Bold)) style += "font-weight:700;";
            if (toe::term::has(p.attr, Attr::Faint)) style += "opacity:.62;";
            if (toe::term::has(p.attr, Attr::Italic)) style += "font-style:italic;";
            if (toe::term::has(p.attr, Attr::Underline)) style += "text-decoration:underline;";
            if (toe::term::has(p.attr, Attr::Strike)) style += "text-decoration:line-through;";
            if (cell.width == 2) style += "display:inline-block;width:2ch;";
            if (style != open) {
                if (!open.empty()) o += "</span>";
                if (!style.empty()) o += "<span style=\"" + style + "\">";
                open = style;
            }
            std::string glyph;
            toe::term::append_utf8(glyph, cell.cp < 0x20 ? U' ' : cell.cp);
            for (const char32_t mk : s.marks_of(cell)) toe::term::append_utf8(glyph, mk);
            escape_html(o, glyph);
        }
        if (!open.empty()) o += "</span>";
        o += '\n';
    }
    o += "</pre>\n";
    return o;
}

/// The screen as plain text, framed, with where the cursor is -- and up to
/// `history` lines of scrollback above it, marked `:` (the screen: `|`).
std::string text(const toe::term::Model& m, const std::string& label, int history = 0) {
    const auto& s = m.screen;
    const auto cur = s.cursor();
    std::string o = "== " + label + " (" + std::to_string(s.size().cols) + "x" + std::to_string(s.size().rows) +
                    (s.on_alt_screen() ? ", alt" : "") + ", cursor " + std::to_string(cur.row.v) + ":" + std::to_string(cur.col.v) +
                    (s.cursor_shown() ? "" : " hidden") + ")\n";
    const std::int64_t top = s.viewport_to_abs(0);
    for (std::int64_t a = std::max<std::int64_t>(0, top - history); a < top + s.size().rows; ++a) {
        std::string line;
        for (const auto& cell : s.abs_row_cells(a))
            if (!cell.spacer()) toe::term::append_utf8(line, cell.cp < 0x20 ? U' ' : cell.cp);
        while (!line.empty() && line.back() == ' ') line.pop_back();
        o += (a < top ? ":" : "|") + line + "\n";
    }
    return o;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 5) {
        std::fprintf(stderr, "usage: zero_shot <zero> <cols> <rows> <script>\n");
        return 2;
    }
    const std::string zero = std::filesystem::absolute(argv[1]);
    int cols = std::atoi(argv[2]), rows = std::atoi(argv[3]);
    std::vector<std::string> script;
    {
        std::ifstream f(argv[4]);
        for (std::string l; std::getline(f, l);) script.push_back(l);
    }
    char tmpl[] = "/tmp/zero-shot-XXXXXX";
    const std::string home = ::mkdtemp(tmpl);
    const std::string sock = home + "/sock";
    std::filesystem::create_directories(home + "/.config/zero");
    ::setenv("HOME", home.c_str(), 1);
    ::setenv("ZERO_SOCKET", sock.c_str(), 1);
    ::setenv("ZERO_NO_TOUR", "1", 1);  // (no first-run help screen over the recording)
    ::setenv("ZERO_STATE", "", 1);
    ::setenv("XDG_CONFIG_HOME", (home + "/.config").c_str(), 1);
    ::setenv("XDG_STATE_HOME", (home + "/.state").c_str(), 1);
    ::setenv("TERM", "xterm-256color", 1);
    ::setenv("COLORTERM", "truecolor", 1);
    ::unsetenv("TMUX");
    ::unsetenv("ZERO_WINDOW");
    ::setenv("SHELL", "/bin/bash", 1);
    ::setenv("PS1", "\\[\\e[38;2;137;180;250m\\]~/src/zero\\[\\e[0m\\] \\[\\e[38;2;203;166;247m\\]❯\\[\\e[0m\\] ", 1);
    ::setenv("PROMPT_COMMAND", "", 1);
    ::setenv("LANG", "C.UTF-8", 1);
    {  // the shells zero starts read these: a plain prompt, no user@host
        std::ofstream(home + "/.bashrc") << "PS1='\\[\\e[38;2;137;180;250m\\]\\w\\[\\e[0m\\] \\[\\e[38;2;203;166;247m\\]❯\\[\\e[0m\\] '\n"
                                             "PROMPT_COMMAND=\nalias ls='ls --color=auto'\nexport HISTFILE=/dev/null\n";
        std::ofstream(home + "/.bash_profile") << ". ~/.bashrc\n";
        std::ofstream(home + "/.config/zero/zero.vibe") << "tabs {\n  shell " + std::string(std::getenv("ZERO_SHOT_SHELL") ? std::getenv("ZERO_SHOT_SHELL") : "bash") + "\n}\n";
    }
    for (const auto& l : script)  // setup first, in the shot's HOME
        if (l.starts_with("sh ")) std::system(("cd \"$HOME\" && " + l.substr(3)).c_str());
    int history = 0;
    std::string window = "work", before;
    for (const auto& l : script) {
        if (l.starts_with("window ")) window = l.substr(7);
        if (l.starts_with("before ")) before += l.substr(7) + "; ";
    }
    if (::chdir(home.c_str()) != 0) return 1;  // (a new window starts where zero was run: the shot's HOME)
    for (const auto& l : script) {
        if (l.starts_with("size ")) std::sscanf(l.c_str() + 5, "%d %d", &cols, &rows);
        if (l.starts_with("history ")) history = std::atoi(l.c_str() + 8);
    }

    toe::term::Config cfg;
    cfg.scrollback_lines = 2000;
    toe::term::Model m{cfg, toe::Extent{cols, rows}};
    winsize ws{static_cast<unsigned short>(rows), static_cast<unsigned short>(cols), 0, 0};
    int master = -1;
    const pid_t pid = ::forkpty(&master, nullptr, nullptr, &ws);
    if (pid == 0) {
        ::execl("/bin/bash", "bash", "--norc", "--noprofile", "-c", (before + "exec \"" + zero + "\" open " + window).c_str(), static_cast<char*>(nullptr));
        ::_exit(127);
    }
    const auto pump = [&](int ms) {
        const auto end = steady_clock::now() + milliseconds(ms);
        for (;;) {
            const auto left = duration_cast<milliseconds>(end - steady_clock::now()).count();
            if (left <= 0) break;
            pollfd p{master, POLLIN, 0};
            if (::poll(&p, 1, static_cast<int>(left)) <= 0) continue;
            char b[65536];
            const ssize_t n = ::read(master, b, sizeof b);
            if (n <= 0) break;
            for (auto& c : toe::term::feed_output(m, std::string_view(b, static_cast<std::size_t>(n))))
                if (auto* w = std::get_if<toe::WriteChild>(&c)) (void)!::write(master, w->bytes.data(), w->bytes.size());
        }
    };
    const auto send = [&](const std::string& s) { (void)!::write(master, s.data(), s.size()); };
    const bool as_text = std::getenv("ZERO_SHOT_TEXT") && *std::getenv("ZERO_SHOT_TEXT") == '1';
    pump(1500);
    for (const auto& l : script) {
        if (l.starts_with("wait ")) pump(std::atoi(l.c_str() + 5));
        else if (l.starts_with("type ")) send(unescape(l.substr(5))), pump(60);
        else if (l.starts_with("prefix ")) send("\x02"), pump(60), send(unescape(l.substr(7))), pump(60);
        else if (l.starts_with("snap ")) pump(400), std::fputs((as_text ? text(m, l.substr(5), history) : html(m, history)).c_str(), stdout);
    }
    pump(600);
    std::fputs((as_text ? text(m, "end", history) : html(m, history)).c_str(), stdout);
    ::kill(pid, SIGKILL);
    ::waitpid(pid, nullptr, 0);
    // the shot's own server: by its socket, never by name
    for (const auto& e : std::filesystem::directory_iterator("/proc")) {
        const std::string p = e.path().filename();
        if (p.find_first_not_of("0123456789") != std::string::npos) continue;
        std::ifstream f("/proc/" + p + "/environ", std::ios::binary);
        std::string env((std::istreambuf_iterator<char>(f)), {});
        if (env.find("ZERO_SOCKET=" + sock + '\0') != std::string::npos) ::kill(std::stoi(p), SIGKILL);
    }
    std::filesystem::remove_all(home);
    return 0;
}
