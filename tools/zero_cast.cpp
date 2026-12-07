// zero_cast: a recording of the real zero, as maya cell frames.
//
// Drives the zero binary in a pty (its own socket and HOME: never your
// zero), plays a script, folds everything it prints into a toe screen -- the
// emulator zero is built on -- and, while it plays, writes that screen as
// maya's GRID PROTOCOL: the binary frames maya sends a cooperating host that
// paints cells itself (render/grid_emit.hpp). A full frame, then a diff of
// the rows that changed, at most 30 a second, each stamped with its time.
// The site's player and tools/cast_gif.py paint those cells; nothing is ever
// screen-captured, so the text stays text, sharp at any size.
//
//   zero_cast <zero> <script> > demo.cast
//
// The file: one JSON line (cols, rows, default colours), then records of
//   u32 time_ms (LE) · ESC _ G <u32 len> <payload> ESC \        (one frame)
//   u32 time_ms (LE) · 'K' <u8 len> <utf8>                     (a key pressed: "⌃B c")
//
// The script, a line each:
//   size <cols> <rows>     dir <path under HOME>   sh <command>  (setup, before)
//   wait <ms>              let it run
//   type <text>            send text at once; \r \n \t \e \xNN \\ escapes
//   say <text>             type it like a person, a key at a time
//   run <text>             say it, then Enter
//   key <name>             enter tab esc up down left right bs space, ^x
//   click <col> <row>      a mouse click there (1-based)
//   prefix <key>           the prefix (Ctrl+B), then <key>
//   # comment

#include <pty.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <poll.h>
#include <unistd.h>

#include <chrono>
#include <cctype>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include <maya/render/canvas.hpp>
#include <maya/render/grid_emit.hpp>
#include <maya/style/style.hpp>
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

std::string key_bytes(std::string_view k) {
    if (k == "enter") return "\r";
    if (k == "tab") return "\t";
    if (k == "esc") return "\x1b";
    if (k == "bs") return "\x7f";
    if (k == "space") return " ";
    if (k == "up") return "\x1b[A";
    if (k == "down") return "\x1b[B";
    if (k == "right") return "\x1b[C";
    if (k == "left") return "\x1b[D";
    if (k.size() == 2 && k[0] == '^') return std::string(1, static_cast<char>(k[1] & 0x1f));
    return std::string(k);
}

// Gruvbox dark for the 16 colours and the defaults: the terminal the demos
// play in (zero itself wears gruvbox-dark too: see zero.vibe below).
constexpr toe::Rgb kAnsi[16] = {{0x28, 0x28, 0x28}, {0xcc, 0x24, 0x1d}, {0x98, 0x97, 0x1a}, {0xd7, 0x99, 0x21},
                                {0x45, 0x85, 0x88}, {0xb1, 0x62, 0x86}, {0x68, 0x9d, 0x6a}, {0xa8, 0x99, 0x84},
                                {0x92, 0x83, 0x74}, {0xfb, 0x49, 0x34}, {0xb8, 0xbb, 0x26}, {0xfa, 0xbd, 0x2f},
                                {0x83, 0xa5, 0x98}, {0xd3, 0x86, 0x9b}, {0x8e, 0xc0, 0x7c}, {0xeb, 0xdb, 0xb2}};
constexpr toe::Rgb kFg{0xeb, 0xdb, 0xb2}, kBg{0x28, 0x28, 0x28};

// The toe screen, as maya cells: colours resolved through the screen's LIVE
// palette (zero's themes rewrite it) to RGB -- the host has no palette to ask
// -- with the starting default pair left unset, so the player's page fills it.
class Caster {
public:
    Caster(int cols, int rows) : canvas_(cols, rows, &pool_) {}

    // The frame that brings the host from the last one to `m`, or "".
    std::string frame(const toe::term::Model& m) {
        using toe::term::Attr;
        const auto& s = m.screen;
        const auto& pal = s.palette();
        const int cols = canvas_.width(), rows = canvas_.height();
        canvas_.clear();
        const std::int64_t top = s.viewport_to_abs(0);
        for (int r = 0; r < rows && r < s.size().rows; ++r) {
            const auto row = s.abs_row_cells(top + r);
            for (int c = 0; c < cols && c < static_cast<int>(row.size()); ++c) {
                const auto& cell = row[static_cast<std::size_t>(c)];
                if (cell.spacer()) continue;  // (the lead below wrote the trail)
                const auto& p = cell.pen;
                toe::Rgb fg = pal.resolve(p.fg, true), bg = pal.resolve(p.bg, false);
                if (toe::term::has(p.attr, Attr::Reverse)) std::swap(fg, bg);
                maya::Style st;
                if (fg != kFg) st = st.with_fg(maya::Color::rgb(fg.r, fg.g, fg.b));
                if (bg != kBg) st = st.with_bg(maya::Color::rgb(bg.r, bg.g, bg.b));
                if (toe::term::has(p.attr, Attr::Bold)) st = st.with_bold();
                if (toe::term::has(p.attr, Attr::Faint)) st = st.with_dim();
                if (toe::term::has(p.attr, Attr::Italic)) st = st.with_italic();
                if (toe::term::has(p.attr, Attr::Underline)) st = st.with_underline();
                if (toe::term::has(p.attr, Attr::Strike)) st = st.with_strikethrough();
                const auto id = pool_.intern(st);
                const char32_t cp = cell.cp < 0x20 ? U' ' : cell.cp;
                if (cell.width == 2 && c + 1 < cols) {
                    canvas_.set(c, r, cp, id, 1);
                    canvas_.set(c + 1, r, U' ', id, 2);
                } else {
                    canvas_.set(c, r, cp, id);
                }
            }
        }
        const auto cur = s.cursor();
        const maya::render::GridCursor gc{cur.row.v, cur.col.v, s.cursor_shown()};

        std::vector<std::uint64_t> now(static_cast<std::size_t>(cols * rows));
        for (int r = 0; r < rows; ++r)
            for (int c = 0; c < cols; ++c) now[static_cast<std::size_t>(r * cols + c)] = canvas_.get(c, r).pack();
        std::string out;
        if (prev_.empty()) {
            maya::render::emit_full(canvas_, pool_, 0, &gc, out, &ack_);
        } else {
            std::vector<int> changed;
            for (int r = 0; r < rows; ++r)
                if (!std::equal(now.begin() + r * cols, now.begin() + (r + 1) * cols, prev_.begin() + r * cols))
                    changed.push_back(r);
            // the cooperating-host dialect: styles sent once, varint runs, and
            // only the spans of a row that changed
            if (!changed.empty())
                maya::render::emit_diff(canvas_, pool_, changed, 0, &gc, out, nullptr, &ack_, prev_.data(), cols, rows);
            else if (gc.row != cursor_.row || gc.col != cursor_.col || gc.visible != cursor_.visible)
                maya::render::emit_cursor(gc, cols, rows, out);
        }
        prev_ = std::move(now);
        cursor_ = gc;
        return out;
    }

private:
    maya::StylePool pool_;
    maya::Canvas canvas_;
    std::vector<std::uint64_t> prev_;
    maya::render::StyleAckSet ack_{.acked = {}, .varint_runs = true};
    maya::render::GridCursor cursor_{-1, -1, false};
};

std::string hex(toe::Rgb c) {
    char b[8];
    std::snprintf(b, sizeof b, "#%02x%02x%02x", c.r, c.g, c.b);
    return b;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: zero_cast <zero> <script> > demo.cast\n");
        return 2;
    }
    const std::string zero = std::filesystem::absolute(argv[1]);
    std::vector<std::string> script;
    {
        std::ifstream f(argv[2]);
        if (!f) { std::fprintf(stderr, "zero_cast: can't read %s\n", argv[2]); return 2; }
        for (std::string l; std::getline(f, l);) script.push_back(l);
    }
    int cols = 100, rows = 26;
    std::string dir = ".";  // where the shell starts, under HOME (zero names the window after it)
    for (const auto& l : script) {
        if (l.starts_with("size ")) std::sscanf(l.c_str() + 5, "%d %d", &cols, &rows);
        if (l.starts_with("dir ")) dir = l.substr(4);
    }

    char tmpl[] = "/tmp/zero-cast-XXXXXX";
    const std::string tmp = ::mkdtemp(tmpl);
    const std::string home = tmp + "/you", sock = tmp + "/sock";
    std::filesystem::create_directories(home + "/.config/zero");
    std::filesystem::create_directories(home + "/.local/bin");
    std::filesystem::create_symlink(zero, home + "/.local/bin/zero");
    ::setenv("PATH", (home + "/.local/bin:/usr/local/bin:/usr/bin:/bin").c_str(), 1);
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
    ::setenv("PROMPT_COMMAND", "", 1);
    ::setenv("LANG", "C.UTF-8", 1);
    ::setenv("USER", "you", 1);
    {  // the shells read these: a plain prompt, no user@host
        const std::string ps1 = "PS1='\\[\\e[38;2;131;165;152m\\]\\w\\[\\e[0m\\] \\[\\e[38;2;254;128;25m\\]❯\\[\\e[0m\\] '\n";
        std::ofstream(home + "/.bashrc") << ps1 << "PROMPT_COMMAND=\nalias ls='ls --color=auto'\nexport HISTFILE=/dev/null\n";
        std::ofstream(home + "/.bash_profile") << ". ~/.bashrc\n";
        std::ofstream(home + "/.config/zero/zero.vibe") << "look {\n  theme gruvbox-dark\n  accent peach\n}\ntabs {\n  shell bash\n}\n";
    }
    for (const auto& l : script)  // setup first, in the cast's HOME (quiet: stdout is the cast)
        if (l.starts_with("sh ")) std::system(("cd \"$HOME\" && { " + l.substr(3) + "; } >/dev/null 2>&1 </dev/null").c_str());
    if (::chdir((home + "/" + dir).c_str()) != 0 && ::chdir(home.c_str()) != 0) return 1;

    toe::term::Config cfg;
    cfg.scrollback_lines = 200;
    toe::term::Model m{cfg, toe::Extent{cols, rows}};
    {  // the terminal it plays in: Catppuccin Mocha (what zero asks for, it answers)
        std::string osc;
        char b[64];
        for (int i = 0; i < 16; ++i) {
            std::snprintf(b, sizeof b, "\x1b]4;%d;rgb:%02x/%02x/%02x\x1b\\", i, kAnsi[i].r, kAnsi[i].g, kAnsi[i].b);
            osc += b;
        }
        (void)toe::term::feed_output(m, osc);
        m.screen.set_default_palette_colors(kFg, kBg);
    }
    winsize ws{static_cast<unsigned short>(rows), static_cast<unsigned short>(cols), 0, 0};
    int master = -1;
    const pid_t pid = ::forkpty(&master, nullptr, nullptr, &ws);
    if (pid == 0) {
        ::execl("/bin/bash", "bash", "--login", static_cast<char*>(nullptr));
        ::_exit(127);
    }

    std::printf("{\"v\":1,\"cols\":%d,\"rows\":%d,\"fg\":\"%s\",\"bg\":\"%s\"}\n", cols, rows, hex(kFg).c_str(),
                hex(kBg).c_str());
    Caster caster{cols, rows};
    const auto t0 = steady_clock::now();
    auto last = t0 - seconds(1);
    bool dirty = true;
    const auto emit = [&] {
        const std::string f = caster.frame(m);
        dirty = false;
        if (f.empty()) return;
        last = steady_clock::now();
        const auto ms = static_cast<std::uint32_t>(duration_cast<milliseconds>(last - t0).count());
        const unsigned char t[4] = {static_cast<unsigned char>(ms), static_cast<unsigned char>(ms >> 8),
                                    static_cast<unsigned char>(ms >> 16), static_cast<unsigned char>(ms >> 24)};
        std::fwrite(t, 1, 4, stdout);
        std::fwrite(f.data(), 1, f.size(), stdout);
    };
    constexpr auto kFrame = milliseconds(33);
    auto sync_since = steady_clock::now();
    const auto pump = [&](int ms) {
        const auto end = steady_clock::now() + milliseconds(ms);
        for (;;) {
            const auto now = steady_clock::now();
            // a program mid synchronized update (DEC 2026) isn't shown, as a
            // terminal wouldn't show it -- up to 150 ms, as terminals cap it
            const bool held = m.screen.sync_active() && now - sync_since < milliseconds(150);
            if (!m.screen.sync_active()) sync_since = now;
            if (dirty && !held && now - last >= kFrame) emit();
            if (now >= end) break;
            auto wake = end;
            if (dirty) wake = std::min(wake, last + kFrame);
            pollfd p{master, POLLIN, 0};
            const auto left = std::max<long>(0, duration_cast<milliseconds>(wake - now).count());
            if (::poll(&p, 1, static_cast<int>(left)) <= 0) continue;
            char b[65536];
            const ssize_t n = ::read(master, b, sizeof b);
            if (n <= 0) break;
            for (auto& c : toe::term::feed_output(m, std::string_view(b, static_cast<std::size_t>(n))))
                if (auto* w = std::get_if<toe::WriteChild>(&c)) (void)!::write(master, w->bytes.data(), w->bytes.size());
            dirty = true;
        }
    };
    const auto send = [&](const std::string& s) { (void)!::write(master, s.data(), s.size()); };
    const auto caption = [&](std::string k) {  // a key, for the player to show
        if (dirty) emit();
        k.resize(std::min<std::size_t>(k.size(), 255));
        const auto ms = static_cast<std::uint32_t>(duration_cast<milliseconds>(steady_clock::now() - t0).count());
        const unsigned char t[6] = {static_cast<unsigned char>(ms), static_cast<unsigned char>(ms >> 8),
                                    static_cast<unsigned char>(ms >> 16), static_cast<unsigned char>(ms >> 24), 'K',
                                    static_cast<unsigned char>(k.size())};
        std::fwrite(t, 1, 6, stdout);
        std::fwrite(k.data(), 1, k.size(), stdout);
    };
    const auto key_name = [](std::string_view k) -> std::string {
        if (k == "enter") return "↵";
        if (k == "tab") return "⇥";
        if (k == "esc") return "esc";
        if (k == "bs") return "⌫";
        if (k == "up") return "↑";
        if (k == "down") return "↓";
        if (k == "left") return "←";
        if (k == "right") return "→";
        if (k == "space") return "space";
        if (k.size() == 2 && k[0] == '^') return std::string("⌃") + static_cast<char>(std::toupper(k[1]));
        return std::string(k);
    };
    std::mt19937 rng{7};  // the same "person" every take
    const auto say = [&](const std::string& s) {
        std::normal_distribution<double> gap{62, 22};
        for (const char c : s) {
            send(std::string(1, c));
            pump(static_cast<int>(std::clamp(gap(rng), 28.0, 160.0)) + (c == ' ' ? 30 : 0));
        }
    };

    pump(900);  // the shell's first prompt
    for (const auto& l : script) {
        if (l.starts_with("wait ")) pump(std::atoi(l.c_str() + 5));
        else if (l.starts_with("type ")) send(unescape(l.substr(5))), pump(40);
        else if (l.starts_with("say ")) say(unescape(l.substr(4)));
        else if (l.starts_with("run ")) say(unescape(l.substr(4))), pump(180), send("\r"), pump(60);
        else if (l.starts_with("click ")) {  // click <col> <row>, 1-based: a press and a release (SGR)
            int cx = 1, cy = 1;
            std::sscanf(l.c_str() + 6, "%d %d", &cx, &cy);
            caption("click");
            send("\x1b[<0;" + std::to_string(cx) + ";" + std::to_string(cy) + "M"), pump(60);
            send("\x1b[<0;" + std::to_string(cx) + ";" + std::to_string(cy) + "m"), pump(40);
        }
        else if (l.starts_with("key ")) caption(key_name(l.substr(4))), send(key_bytes(l.substr(4))), pump(40);
        else if (l.starts_with("prefix "))
            caption("⌃B " + key_name(l.substr(7))), send("\x02"), pump(380), send(key_bytes(l.substr(7))), pump(40);
    }
    pump(300);
    if (dirty) emit();
    std::fflush(stdout);
    ::kill(pid, SIGKILL);
    ::waitpid(pid, nullptr, 0);
    // the cast's own server: by its socket, never by name
    for (const auto& e : std::filesystem::directory_iterator("/proc")) {
        const std::string p = e.path().filename();
        if (p.find_first_not_of("0123456789") != std::string::npos) continue;
        std::ifstream f("/proc/" + p + "/environ", std::ios::binary);
        std::string env((std::istreambuf_iterator<char>(f)), {});
        if (env.find("ZERO_SOCKET=" + sock + '\0') != std::string::npos) ::kill(std::stoi(p), SIGKILL);
    }
    std::filesystem::remove_all(tmp);
    return 0;
}
