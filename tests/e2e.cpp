// End-to-end: real zero binary, real ptys, an emulated OUTER terminal.
//
// Each "Term" runs `zero …` on a pty and folds everything zero writes into a
// toe terminal model: that model IS the user's terminal emulator. So we can
// assert what a user would see, including what landed in the terminal's own
// scrollback, which is the whole point of zero.
//
// Isolated: its own socket in a temp dir, /bin/sh with a fixed prompt. Never
// touches the user's sessions. Every wait is bounded.

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <poll.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

#include <toe/term/update.hpp>

#include "zero/sys/sys.hpp"
#include "zero/term/snapshot.hpp"

using namespace std::chrono;
using namespace zero;

namespace {

int failures = 0;
std::string sock_dir;

#define EXPECT(cond, ...)                                                              \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            ++failures;                                                                \
            std::fprintf(stderr, "  \x1b[31mFAIL\x1b[0m %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::fprintf(stderr, "       " __VA_ARGS__);                               \
            std::fprintf(stderr, "\n");                                                \
        }                                                                              \
    } while (0)

std::vector<std::string> base_env() {
    return {"ZERO_SOCKET=" + sock_dir + "/sock", "SHELL=/bin/sh", "TERM=xterm-256color", "PS1=$ ",
            "ENV=", "HOME=" + sock_dir, "ZERO_SESSION=", "ZERO_PREFIX="};
}

class Term {
public:
    Term(std::vector<std::string> argv, int cols = 100, int rows = 30)
        : model_{[] {
                     toe::term::Config c;
                     c.scrollback_lines = 20000;
                     return c;
                 }(),
                 toe::Extent{cols, rows}} {
        sys::SpawnSpec spec;
        spec.argv = std::move(argv);
        spec.size = {static_cast<std::uint16_t>(cols), static_cast<std::uint16_t>(rows)};
        spec.env = base_env();
        auto s = sys::spawn_pty(spec);
        if (!s) {
            std::fprintf(stderr, "spawn: %s\n", s.error().c_str());
            std::exit(2);
        }
        fd_ = std::move(s->master);
        pid_ = s->pid;
    }
    ~Term() {
        if (pid_ > 0) {
            ::kill(pid_, SIGKILL);
            ::waitpid(pid_, nullptr, 0);
        }
    }

    void type(std::string_view s) { sys::write_all(fd_.get(), s.data(), s.size()); }

    /// Pump output until `pred` holds or `ms` pass. Returns pred().
    template <class F>
    bool until(F&& pred, int ms = 5000) {
        const auto deadline = steady_clock::now() + milliseconds(ms);
        while (!pred()) {
            const auto left = duration_cast<milliseconds>(deadline - steady_clock::now()).count();
            if (left <= 0) return false;
            pump(static_cast<int>(left));
        }
        return true;
    }
    bool wait_text(std::string_view s, int ms = 5000) { return until([&] { return screen_has(s); }, ms); }

    /// Read whatever is there within `ms`. Like a real terminal, a frame begun
    /// with ?2026h is only "shown" once it ends: keep reading until it does.
    bool pump(int ms) {
        if (!pump_once(ms)) return false;
        for (int i = 0; i < 200 && model_.screen.sync_active(); ++i)
            if (!pump_once(50)) break;
        return true;
    }
    bool pump_once(int ms) {
        pollfd p{fd_.get(), POLLIN, 0};
        if (::poll(&p, 1, ms) <= 0) return false;
        char buf[65536];
        const ssize_t n = ::read(fd_.get(), buf, sizeof buf);
        if (n <= 0) {
            exited_ = true;
            return false;
        }
        raw_.append(buf, static_cast<std::size_t>(n));
        for (auto& c : toe::term::feed_output(model_, std::string_view(buf, static_cast<std::size_t>(n))))
            if (auto* w = std::get_if<toe::WriteChild>(&c)) type(w->bytes);  // answer queries like a terminal
        return true;
    }
    void drain(int ms = 150) {
        while (pump(ms)) {}
    }

    std::string row(int r) const { return line(model_.screen.viewport_to_abs(r)); }
    std::string line(std::int64_t abs) const {
        std::string out;
        for (const auto& c : model_.screen.abs_row_cells(abs)) {
            if (c.spacer()) continue;
            term::append_utf8(out, c.cp);
        }
        while (!out.empty() && out.back() == ' ') out.pop_back();
        return out;
    }
    bool screen_has(std::string_view s) const {
        for (int r = 0; r < model_.screen.size().rows; ++r)
            if (row(r).find(s) != std::string::npos) return true;
        return false;
    }
    /// Does the terminal's OWN history (above the screen) contain `s`?
    bool history_has(std::string_view s) const {
        const auto top = model_.screen.viewport_to_abs(0);
        for (std::int64_t a = 0; a < top; ++a)
            if (line(a).find(s) != std::string::npos) return true;
        return false;
    }
    int history_rows() const { return model_.screen.history_rows(); }
    int rows() const { return model_.screen.size().rows; }
    std::string bar() const { return row(rows() - 1); }
    /// Column (1-based) where `s` starts on screen row `r` (0-based), or 0.
    int column_of(int r, std::string_view s) const {
        int col = 0;
        for (const auto& c : model_.screen.row(toe::Row{r})) {
            if (c.spacer()) { ++col; continue; }
            std::string rest;
            int k = col;
            for (const auto& d : model_.screen.row(toe::Row{r}).subspan(static_cast<std::size_t>(col))) {
                if (!d.spacer()) term::append_utf8(rest, d.cp);
                if (++k - col > 40) break;
            }
            if (rest.starts_with(s)) return col + 1;
            ++col;
        }
        return 0;
    }
    /// A left click at (col, row), 1-based, as SGR mouse bytes.
    void click(int col, int row1) {
        type("\x1b[<0;" + std::to_string(col) + ";" + std::to_string(row1) + "M");
        type("\x1b[<0;" + std::to_string(col) + ";" + std::to_string(row1) + "m");
    }
    bool mouse_on() const { return model_.screen.mouse_mode() != toe::term::Screen::MouseMode::off; }
    bool on_alt() const { return model_.screen.on_alt_screen(); }
    bool exited() const { return exited_; }
    void dump() const {
        if (const char* p = std::getenv("ZERO_E2E_RAW")) {
            static int n = 0;
            if (FILE* f = std::fopen((std::string(p) + std::to_string(n++)).c_str(), "w")) {
                std::fwrite(raw_.data(), 1, raw_.size(), f);
                std::fclose(f);
            }
        }
        std::fprintf(stderr, "    ┌ screen (%s, history %d)\n", on_alt() ? "alt" : "primary", history_rows());
        for (int r = 0; r < model_.screen.size().rows; ++r) std::fprintf(stderr, "    │%s\n", row(r).c_str());
    }

private:
    toe::term::Model model_;
    Fd fd_;
    pid_t pid_ = -1;
    std::string raw_;
    bool exited_ = false;
};

constexpr char kPrefix[] = "\x02";

std::string zero_bin() { return ZERO_BIN; }

int run_zero(std::vector<std::string> args, std::string* out = nullptr) {
    Term t([&] {
        std::vector<std::string> a{zero_bin()};
        a.insert(a.end(), args.begin(), args.end());
        return a;
    }());
    t.until([&] { return t.exited(); }, 5000);
    if (out) {
        *out = "";
        for (int r = 0; r < 30; ++r) *out += t.row(r) + "\n";
    }
    return 0;
}

void section(const char* name) { std::printf("\x1b[1m▸ %s\x1b[0m\n", name); }

}  // namespace

int main() {
    char tmpl[] = "/tmp/zero-e2e-XXXXXX";
    sock_dir = ::mkdtemp(tmpl);
    std::signal(SIGPIPE, SIG_IGN);
    const auto t_start = steady_clock::now();

    {
        section("attach starts a server and a shell, with the tab bar on the last row");
        Term a({zero_bin(), "attach", "work"});
        EXPECT(a.wait_text("$"), "no prompt");
        EXPECT(a.until([&] { return a.bar().find("zero") != std::string::npos && a.bar().find("work") != std::string::npos; }),
               "no tab bar: '%s'", a.bar().c_str());
        EXPECT(!a.mouse_on(), "zero must leave the mouse to the terminal while idle");

        section("output streams into the OUTER terminal's native scrollback, bar stays put");
        a.type("for i in $(seq 1 300); do echo line$i; done\r");
        EXPECT(a.wait_text("line300"), "loop output missing");
        a.drain();
        EXPECT(a.history_has("line1") && a.history_has("line150"), "scrollback missing early lines (history %d)",
               a.history_rows());
        EXPECT(a.history_rows() >= 270, "history only %d rows", a.history_rows());
        EXPECT(!a.history_has("⚡ zero"), "the bar leaked into scrollback");
        EXPECT(a.bar().find("work") != std::string::npos, "bar gone after output: '%s'", a.bar().c_str());
        EXPECT(a.row(a.rows() - 2).find("$") != std::string::npos, "prompt not just above the bar");

        section("keystroke round-trip latency");
        {
            std::vector<double> lat;
            for (int i = 0; i < 40; ++i) {
                const std::string ch(1, static_cast<char>('a' + i % 26));
                const auto t0 = steady_clock::now();
                a.type(ch);
                const std::string want = std::string("$ ") + std::string(static_cast<std::size_t>(i + 1), 'x');
                (void)want;
                a.pump(1000);
                lat.push_back(duration<double, std::micro>(steady_clock::now() - t0).count());
            }
            a.type("\x15");  // ^U: clear the line
            std::sort(lat.begin(), lat.end());
            std::printf("    echo latency p50 %.0f µs, p95 %.0f µs (client→server→pty→server→client)\n",
                        lat[lat.size() / 2], lat[lat.size() * 95 / 100]);
        }

        section("clear (ED 2) wipes the bar row on the terminal: zero redraws it");
        a.type("printf '\\033[2J\\033[H'\r");  // ED 2 (not `clear`: its ED 3 would empty the history)
        a.drain(300);
        EXPECT(a.bar().find("work") != std::string::npos, "bar not redrawn after clear: '%s'", a.bar().c_str());

        section("detach keeps the session and gives the terminal back");
        a.drain();
        a.type(kPrefix);
        a.type("d");
        EXPECT(a.until([&] { return a.exited(); }), "client did not exit on detach");
        EXPECT(a.bar().find("zero") == std::string::npos, "bar left behind after detach");
    }

    {
        section("re-attach replays history into native scrollback");
        Term b({zero_bin(), "attach", "work"});
        EXPECT(b.wait_text("$"), "no prompt after re-attach");
        b.drain();
        // (line300 and its neighbours were on screen when the ED 2 above erased them)
        EXPECT(b.history_has("line10") && b.history_has("line250") && !b.history_has("line300"),
               "replayed scrollback incomplete (history %d)", b.history_rows());
        if (std::getenv("ZERO_E2E_DEBUG")) {
            for (std::int64_t r = 0; r < b.history_rows(); r += 20) std::fprintf(stderr, "    h%04lld │%s\n", static_cast<long long>(r), b.line(r).c_str());
            b.dump();
        }

        section("a second session, then switch back (prefix c, prefix l)");
        b.type(kPrefix);
        b.type("c");
        b.drain(300);
        b.type("echo SECOND-SESSION\r");
        EXPECT(b.wait_text("SECOND-SESSION"), "second session didn't echo");
        EXPECT(!b.history_has("line10"), "new session's scrollback should be its own");
        b.type(kPrefix);
        b.type("l");
        EXPECT(b.until([&] { return b.history_has("line10"); }), "switch back didn't restore scrollback");
        b.drain();
        EXPECT(!b.screen_has("SECOND-SESSION") && !b.history_has("SECOND-SESSION"), "other session leaked");

        section("full-screen programs use the alternate screen, scrollback untouched");
        const int hist_before = b.history_rows();
        b.type("printf '\\033[?1049h\\033[2J\\033[HFULLSCREEN'; read x; printf '\\033[?1049l'\r");
        EXPECT(b.until([&] { return b.on_alt() && b.screen_has("FULLSCREEN"); }), "alt screen not entered");
        EXPECT(b.until([&] { return b.bar().find("zero") != std::string::npos; }), "no bar on the alt screen");
        b.type("\r");
        EXPECT(b.until([&] { return !b.on_alt(); }), "alt screen not left");
        b.drain();
        EXPECT(b.history_rows() >= hist_before, "scrollback shrank: %d → %d", hist_before, b.history_rows());

        section("the panel opens inline above the bar (no alt screen), takes the mouse, closes cleanly");
        b.drain();
        const std::string above = b.row(b.rows() - 2);
        const int hist0 = b.history_rows();
        b.type(kPrefix);
        b.type("s");
        EXPECT(b.until([&] { return b.screen_has("sessions"); }), "panel not shown");
        if (!b.screen_has("sessions") || std::getenv("ZERO_E2E_DEBUG")) b.dump();
        EXPECT(!b.on_alt(), "the panel must be inline, not on the alternate screen");
        EXPECT(b.mouse_on(), "the panel should take the mouse while open");
        EXPECT(b.screen_has("New session") && b.screen_has("Detach"), "panel missing its actions");
        b.type("\x1b");
        EXPECT(b.until([&] { return !b.screen_has("sessions"); }), "panel didn't close");
        b.drain();
        EXPECT(b.row(b.rows() - 2) == above, "row under the panel not restored: '%s' vs '%s'",
               b.row(b.rows() - 2).c_str(), above.c_str());
        EXPECT(!b.mouse_on(), "mouse not handed back after the panel");
        EXPECT(b.history_rows() == hist0, "the panel touched scrollback (%d → %d)", hist0, b.history_rows());

        section("everything by mouse: open from the bar, click a session to switch");
        b.type(kPrefix);
        b.type("s");
        EXPECT(b.until([&] { return b.screen_has("sessions"); }), "panel not shown");
        {
            // the bar's tab for session 2
            const int col = b.column_of(b.rows() - 1, "2 ");
            EXPECT(col > 0, "no tab 2 on the bar: '%s'", b.bar().c_str());
            b.click(col + 2, b.rows());
            EXPECT(b.until([&] { return b.screen_has("SECOND-SESSION"); }), "clicking tab 2 didn't switch");
            b.drain();
            EXPECT(!b.mouse_on(), "mouse not handed back after switching");
        }
        b.type(kPrefix);
        b.type("s");
        EXPECT(b.until([&] { return b.screen_has("sessions"); }), "panel not shown");
        {
            // a row in the panel list: click the first session's name
            int r = -1, col = 0;
            for (int y = 0; y < b.rows() - 1 && r < 0; ++y)
                if (int c = b.column_of(y, "work "); c > 0 && b.row(y).find("│") != std::string::npos) { r = y; col = c; }
            EXPECT(r >= 0, "no 'work' row in the panel");
            if (std::getenv("ZERO_E2E_DEBUG")) { std::fprintf(stderr, "click row %d col %d\n", r, col); b.dump(); }
            if (r >= 0) b.click(col + 1, r + 1);
            EXPECT(b.until([&] { return b.history_has("line10"); }), "clicking the row didn't switch back");
            if (std::getenv("ZERO_E2E_DEBUG")) b.dump();
        }

        section("rename by mouse");
        b.drain();
        b.type(kPrefix);
        b.type("s");
        EXPECT(b.until([&] { return b.screen_has("Rename"); }), "panel not shown");
        if (int col = b.column_of(b.rows() - 2, "✎ Rename"); col > 0) {
            b.click(col + 1, b.rows() - 1);
            b.drain(200);
            b.type("\x15renamed\r");
            EXPECT(b.until([&] { return b.bar().find("renamed") != std::string::npos; }), "rename didn't show on the bar: '%s'",
                   b.bar().c_str());
        } else {
            EXPECT(false, "no Rename button");
        }
        b.type("\x1b");
        b.drain();

        section("keys panel");
        b.type(kPrefix);
        b.type("?");
        EXPECT(b.until([&] { return b.screen_has("detach"); }), "keys not shown");
        b.type("\x1b");
        b.type("\x1b");
        EXPECT(b.until([&] { return !b.screen_has("jump to that session"); }), "keys didn't close");
        b.drain();
        b.type(kPrefix);
        b.type("d");
        b.until([&] { return b.exited(); });
    }

    {
        section("zero ls / rename / kill");
        std::string out;
        run_zero({"ls"}, &out);
        EXPECT(out.find("renamed") != std::string::npos, "ls missing session:\n%s", out.c_str());
        run_zero({"rename", "renamed", "work"}, &out);
        run_zero({"ls"}, &out);
        EXPECT(out.find("work") != std::string::npos, "rename didn't stick:\n%s", out.c_str());
        run_zero({"new", "-d", "bg", "--", "sh", "-c", "echo hi; sleep 30"});
        run_zero({"ls"}, &out);
        EXPECT(out.find("bg") != std::string::npos, "detached new missing:\n%s", out.c_str());
        run_zero({"kill", "bg"});
        run_zero({"ls"}, &out);
        EXPECT(out.find(" bg ") == std::string::npos, "kill didn't remove:\n%s", out.c_str());
        run_zero({"kill-server"});
    }

    std::filesystem::remove_all(sock_dir);
    const auto ms = duration_cast<milliseconds>(steady_clock::now() - t_start).count();
    std::printf("%s (%lld ms)\n", failures ? "\x1b[31mFAILED\x1b[0m" : "\x1b[32mall e2e checks passed\x1b[0m",
                static_cast<long long>(ms));
    return failures ? 1 : 0;
}
