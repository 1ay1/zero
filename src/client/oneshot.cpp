// One-shot commands: talk to the server, print, exit. No raw mode, no loop.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <sstream>

#include "zero/client/settings.hpp"
#include "zero/core/text.hpp"
#include "zero/oneshot.hpp"
#include "zero/sys/sys.hpp"
#include "zero/ui/overlay.hpp"
#include "zero/ui/theme.hpp"

namespace zero::oneshot {

namespace {


std::int64_t now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

constexpr std::string_view kClosed = "server closed the connection";

class Conn {
public:
    static std::expected<Conn, std::string> open(bool spawn) {
        auto path = sys::socket_path();
        if (!path) return std::unexpected(path.error());
        if (!spawn && !sys::connect_at(*path)) return std::unexpected(std::string(sys::kNotRunning));
        auto fd = sys::connect_server();  // (another version hands over to this one first)
        if (!fd) return std::unexpected(fd.error());
        Conn c{std::move(*fd)};
        proto::Hello h;
        h.mode = proto::HelloMode::query;
        h.size = sys::tty_size(1);
        if (const int um = sys::current_umask(); um >= 0) h.umask = static_cast<std::uint16_t>(um);  // (`zero new -d`: its shell is this one's kind)
        h.env = sys::terminal_env();
        c.send(h);
        return c;
    }

    void send(const proto::ClientMsg& m) {
        std::string f;
        wire::append_frame(f, m);
        (void)s_.write_all(f.data(), f.size());
    }

    /// Next message, waiting up to `ms`.
    std::expected<proto::ServerMsg, std::string> next(int ms = 3000) {
        for (;;) {
            auto m = frames_.next();
            if (!m) return std::unexpected(std::string("corrupt reply"));
            if (*m) return std::move(**m);
            auto r = read_some(ms);
            if (!r) return std::unexpected(r.error());
            frames_.feed(*r);
        }
    }

    /// Send, then wait for the Windows reply to a List sent after it: the
    /// server handles one connection's messages in order, so when the list
    /// arrives the command is done. Notices on the way are printed.
    std::expected<proto::Windows, std::string> sync(int* errors = nullptr, bool* told = nullptr) {
        send(proto::List{});
        for (;;) {
            auto m = next();
            if (!m) return std::unexpected(m.error());
            if (auto* s = std::get_if<proto::Windows>(&*m)) return std::move(*s);
            if (auto* n = std::get_if<proto::Notice>(&*m)) {
                if (told) *told = true;
                const bool bad = n->level == proto::Level::error;
                if (bad && errors) ++*errors;
                std::fprintf(bad ? stderr : stdout, "%s%s\x1b[0m\n", bad ? "\x1b[31mzero: " : "\x1b[32m✓ ",
                             text::plain(n->text).c_str());
            }
        }
    }

private:
    explicit Conn(sys::Stream s) : s_{std::move(s)} {}

    std::expected<std::string, std::string> read_some(int ms) {
        char buf[65536];
        auto n = s_.read_blocking(buf, sizeof buf, ms);
        if (!n && n.error().code == std::errc::timed_out) return std::unexpected(std::string("server didn't answer"));
        if (!n || *n == 0) return std::unexpected(std::string(kClosed));
        return std::string(buf, *n);
    }

    sys::Stream s_;
    wire::FrameReader<proto::ServerMsg> frames_;
};

/// Ask the server one thing, and wait until it's done. A server that restarts
/// (an upgrade) says all it owes before it goes, so a connection that ends
/// without a word is one it never got to: asked again, of the next one.
std::expected<proto::Windows, std::string> ask(const proto::ClientMsg& what, bool spawn = false, int* errors = nullptr) {
    for (int tries = 5;;) {
        auto c = Conn::open(spawn);
        if (!c) return std::unexpected(c.error());
        c->send(what);
        bool told = false;
        auto s = c->sync(errors, &told);
        if (s || told || s.error() != kClosed || --tries == 0) return s;
    }
}

int fail(const std::string& e) {
    std::fprintf(stderr, "zero: %s\n", e.c_str());
    return 1;
}

}  // namespace

namespace {
std::string clean(const std::string& s) { return text::plain(s); }  // (a name or a folder is never a control)
}  // namespace

int list(bool tsv) {
    // (tsv: the listing then carries each tab's screen)
    auto s = tsv ? ask(proto::Watch{true, proto::kWatchAll}) : ask(proto::List{});
    if (tsv) {
        // W  name  tabs  terminals-showing-it  last-active-ms
        // T  label program cwd  last-lines (its screen's last few lines, \n as "\n"; older readers ignore it)
        if (!s) return s.error() == sys::kNotRunning ? 0 : fail(s.error());
        const auto tail = [](const proto::ScreenShot& sh) {
            int last = static_cast<int>(sh.rows.size()) - 1;
            const auto text = [&](int r) {
                std::string t;
                for (const auto& run : sh.rows[static_cast<std::size_t>(r)]) t += run.text;
                while (!t.empty() && t.back() == ' ') t.pop_back();
                return t;
            };
            while (last >= 0 && text(last).empty()) --last;
            std::string out;
            for (int r = std::max(0, last - 7); r <= last; ++r) {
                std::string t = text(r);
                if (t.size() > 160) {  // (cut whole: never half a character)
                    std::size_t cut = 160;
                    while (cut > 0 && (static_cast<unsigned char>(t[cut]) & 0xC0) == 0x80) --cut;
                    t.resize(cut);
                }
                for (char& ch : t)
                    if (ch == '\t' || ch == '\r' || static_cast<unsigned char>(ch) < 0x20) ch = ' ';
                std::string esc;
                for (char ch : t) esc += ch == '\\' ? std::string("\\\\") : std::string(1, ch);
                if (!out.empty()) out += "\\n";
                out += esc;
            }
            return out;
        };
        for (const auto& w : s->list) {
            std::int64_t active = 0;
            for (const auto& t : w.tabs) active = std::max(active, t.active_ms);
            std::printf("W\t%s\t%zu\t%u\t%lld\n", clean(w.name).c_str(), w.tabs.size(), w.clients, static_cast<long long>(active));
            for (const auto& t : w.tabs)
                std::printf("T\t%s\t%s\t%s\t%s\n", clean(t.label).c_str(), clean(t.program).c_str(), clean(t.cwd).c_str(), tail(t.screen).c_str());
        }
        return 0;
    }
    if (!s) {
        if (s.error() == sys::kNotRunning) {
            std::printf("\x1b[2mno windows\x1b[0m\n");
            return 0;
        }
        return fail(s.error());
    }
    const auto w = sys::tty_size(1).cols;
    std::fputs(ui::table(*s, sys::is_terminal(1) ? w : 100, now_ms()).c_str(), stdout);
    return 0;
}

int kill(const std::string& name) {
    if (name.empty()) return fail("which window? (zero close <name>)");
    int errors = 0;
    auto s = ask(proto::Close{0, name}, false, &errors);
    if (!s) return fail(s.error());
    if (!errors) std::printf("\x1b[32m✓\x1b[0m closed window %s\n", name.c_str());
    return errors ? 1 : 0;
}

int env(const std::string& shell) {
    const std::string path = sys::session_path();
    const char* own = std::getenv("SHELL");
    const std::string sh = shell.empty() && own ? own : shell;
    const bool fish = sh == "fish" || sh.ends_with("/fish");
    std::istringstream in(path.empty() ? std::string{} : sys::read_file(path).value_or(""));
    for (std::string line; std::getline(in, line);) {
        constexpr std::string_view kLine = "__zero_env ";
        if (!line.starts_with(kLine)) continue;
        const std::string_view kv = std::string_view(line).substr(kLine.size());
        const std::string name(kv.substr(0, kv.find(' ')));
        const std::string value(name.size() < kv.size() ? kv.substr(name.size() + 1) : std::string_view{});
        if (value.empty()) std::printf(fish ? "set -e %s;\n" : "unset %s;\n", name.c_str());
        else if (fish) std::printf("set -gx %s %s;\n", name.c_str(), value.c_str());
        else std::printf("export %s=%s;\n", name.c_str(), value.c_str());
    }
    return 0;
}

int rename(const std::string& from, const std::string& to) {
    if (from.empty() || to.empty()) return fail("usage: zero rename <from> <to>");
    int errors = 0;
    auto s = ask(proto::Rename{0, from, to}, false, &errors);
    if (!s) return fail(s.error());
    if (!errors) std::printf("\x1b[32m✓\x1b[0m %s → %s\n", from.c_str(), to.c_str());
    return errors ? 1 : 0;
}

int create_detached(const std::string& name, const std::vector<std::string>& command, const std::string& cwd) {
    int errors = 0;
    // (no command: the shell picked in Settings, as `zero new` without -d)
    auto s = ask(proto::NewWindow{name, cwd, command.empty() ? client::Settings::load().shell_command() : command}, true, &errors);
    if (!s) return fail(s.error());
    return errors ? 1 : 0;
}

int restart_server() {
    auto path = sys::socket_path();
    if (!path) return fail(path.error());
    if (auto h = sys::hand_over(*path); !h) return fail(h.error());
    if (sys::can_hand_over())
        std::printf("\x1b[32m✓\x1b[0m zero restarted as this version · every window and program kept\n");
    else  // (no exec here: each tab's shell starts anew, in its folder, under its screen)
        std::printf("\x1b[32m✓\x1b[0m zero restarted as this version · every window kept, each tab's shell started again in its folder\n");
    return 0;
}

int kill_server() {
    auto c = Conn::open(false);
    if (!c) return fail(c.error());
    c->send(proto::Shutdown{});
    for (;;) {
        auto m = c->next(10000);
        if (m) continue;                 // (what it says on its way out)
        if (m.error() == kClosed) break;  // its end closed: the server is gone
        return fail("zero hasn't stopped (" + m.error() + "): its windows and programs are still running");
    }
    std::printf("\x1b[32m✓\x1b[0m zero stopped · every window closed\n");
    return 0;
}

}  // namespace zero::oneshot
