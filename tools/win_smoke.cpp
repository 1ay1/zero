// tools/win_smoke.cpp — zero end to end on Windows, in a real (pseudo)
// console: a ConPTY runs `zero open`, keys go in, the shell's answer must
// come out, then detach (^B d) must give the terminal back and leave the
// window running.
//
//   win_smoke <zero.exe>        (ZERO_SOCKET should point somewhere private)

#include <maya/runtime.hpp>

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

namespace mp = maya::platform;
using namespace std::chrono_literals;

namespace {

struct Term {
    mp::native_pty pty;
    std::string seen;

    void pump(std::chrono::milliseconds for_) {
        const auto end = std::chrono::steady_clock::now() + for_;
        char buf[65536];
        while (std::chrono::steady_clock::now() < end) {
            auto n = pty.read_some(buf, sizeof buf);
            if (n && *n > 0) {
                seen.append(buf, *n);
                answer();
                continue;
            }
            if (n && *n == 0) return;
            std::this_thread::sleep_for(5ms);
        }
    }
    bool wait_for(std::string_view what, std::chrono::milliseconds limit) {
        const auto end = std::chrono::steady_clock::now() + limit;
        while (std::chrono::steady_clock::now() < end) {
            if (seen.find(what) != std::string::npos) return true;
            pump(50ms);
        }
        return seen.find(what) != std::string::npos;
    }
    void type(std::string_view s) {
        std::size_t off = 0;
        while (off < s.size()) {
            auto n = pty.write_some(s.data() + off, s.size() - off);
            if (n) off += *n;
            else std::this_thread::sleep_for(2ms);
        }
    }
    // Answer the terminal queries a real terminal would (cursor position,
    // device attributes), as ConPTY passes them through.
    std::size_t answered = 0;
    void answer() {
        for (;;) {
            const auto dsr = seen.find("\x1b[6n", answered);
            const auto da = seen.find("\x1b[c", answered);
            const auto next = std::min(dsr, da);
            if (next == std::string::npos) break;
            type(next == dsr ? "\x1b[1;1R" : "\x1b[?62;22c");
            answered = next + 3;
        }
    }
};

void stop_server(const std::string& zero, const std::string& socket) {
    if (socket.empty()) return;  // never guess at the user's default socket
    mp::process_spec s;
    s.argv = {zero, "kill-server"};
    s.env = {{"ZERO_SOCKET", socket}, {"ZERO_STATE", ""}};
    s.stdout_to = s.stderr_to = mp::stream_to::null;
    if (auto p = mp::native_process::spawn(s))
        for (int i = 0; i < 300 && !p->reap(); ++i) std::this_thread::sleep_for(10ms);
}

struct StopSmokeServer {
    std::string zero, socket;
    ~StopSmokeServer() { stop_server(zero, socket); }
};

std::string printable(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '\x1b') out += "\\e";
        else if (c == '\r') out += "\\r";
        else if (c == '\n') out += "\\n\n";
        else if (static_cast<unsigned char>(c) < 0x20) out += "^" + std::string(1, static_cast<char>(c + 64));
        else out += c;
    }
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return std::fprintf(stderr, "usage: win_smoke <zero.exe> [fake_ssh.exe]\n"), 2;
    const std::string zero = argv[1];
    const char* socket = std::getenv("ZERO_SOCKET");
    StopSmokeServer cleanup{zero, socket ? socket : ""};
    // The tab's shell: a POSIX sh (this test types $((...))): $ZERO_SMOKE_SHELL,
    // else $SHELL when it's a file here (MSYS2 sets it), else Git's bash.
    std::string sh;
    for (const char* k : {"ZERO_SMOKE_SHELL", "SHELL"})
        if (const char* s = std::getenv(k); s && *s && mp::path_exists(s)) { sh = s; break; }
    if (sh.empty())
        for (const char* root : {"ProgramFiles", "LOCALAPPDATA"})
            if (const char* r = std::getenv(root); r && *r)
                for (const char* sub : {"Git\\bin\\bash.exe", "Programs\\Git\\bin\\bash.exe"})
                    if (const auto p = mp::join_path(r, sub); sh.empty() && mp::path_exists(p)) sh = p;
    if (sh.empty()) return std::fprintf(stderr, "skip: no POSIX shell here (set ZERO_SMOKE_SHELL)\n"), 0;
    mp::pty_spec spec;
    spec.argv = {zero, "open", "smoke"};
    spec.cols = 100;
    spec.rows = 30;
    spec.env = {{"ZERO_NO_TOUR", "1"}, {"SHELL", sh}};
    // native_pty may start with a clean environment: carry the isolated test
    // paths into zero so user config and the user's active window cannot leak in.
    for (const char* key : {"PATH", "HOME", "XDG_CONFIG_HOME", "APPDATA", "TERM", "LANG", "ZERO_SOCKET", "ZERO_STATE", "ZERO_WINDOW", "ZERO_NESTED"})
        if (const char* value = std::getenv(key)) spec.env.emplace_back(key, value);
    auto p = mp::native_pty::spawn(spec);
    if (!p) return std::fprintf(stderr, "spawn failed\n"), 1;
    Term t{std::move(*p)};

    int fails = 0;
    const auto check = [&](bool ok, const char* what) {
        std::fprintf(stderr, "%s %s\n", ok ? "ok  " : "FAIL", what);
        if (!ok) ++fails;
    };

    t.pump(1500ms);   // attach, the bar, the shell's prompt
    t.type("echo zero-says-$((6*7))\r");
    check(t.wait_for("zero-says-42", 8s), "a command typed into the tab ran in its shell, and its output came back");
    t.type("\x02");   // ^B d: detach
    t.pump(300ms);
    t.type("d");
    {
        // detached: `zero open` ended (the terminal is the shell's again),
        // so the pseudo-console's output ends
        bool ended = false;
        const auto end = std::chrono::steady_clock::now() + 5s;
        char buf[65536];
        while (!ended && std::chrono::steady_clock::now() < end) {
            auto n = t.pty.read_some(buf, sizeof buf);
            if (n && *n > 0) { t.seen.append(buf, *n); t.answer(); continue; }
            if (n && *n == 0) ended = true;
            else if (!n && n.error().code != std::errc::operation_would_block) ended = true;
            else std::this_thread::sleep_for(10ms);
        }
        check(ended, "^B d detached: zero open ended and gave the terminal back");
    }
    // The window kept running: open it again, its output is still there,
    // and its shell still answers.
    if (!fails) {
        auto p2 = mp::native_pty::spawn(spec);
        if (!p2) return std::fprintf(stderr, "spawn failed\n"), 1;
        Term t2{std::move(*p2)};
        check(t2.wait_for("zero-says-42", 8s), "reattached: the tab's earlier output came back with it");
        t2.type("echo again-$((7*6))\r");
        check(t2.wait_for("again-42", 8s), "reattached: the same shell still answers");
        t2.type("exit\r");   // the last tab ends: the window and the server with it
        t2.pump(2000ms);
        if (fails) std::fprintf(stderr, "---- the reattached terminal saw ----\n%s\n", printable(t2.seen.substr(t2.seen.size() > 4000 ? t2.seen.size() - 4000 : 0)).c_str());
    }
    if (fails) {
        std::fprintf(stderr, "---- the outer terminal saw (%zu bytes) ----\n%s\n", t.seen.size(), printable(t.seen.substr(t.seen.size() > 6000 ? t.seen.size() - 6000 : 0)).c_str());
    }
    // zero ssh: another machine's zero, through ssh, in this terminal. The
    // stand-in ssh runs the remote command in this machine's POSIX shell, on
    // a socket of the remote's own -- the whole client side of `zero ssh` on
    // Windows: the probe, the session (ssh owning the console), detaching
    // back to here, and the window still running over there.
    if (!fails && argc > 2) {
        const std::string dir = mp::join_path(mp::current_dir(), "smoke-remote");
        (void)mp::ensure_private_dir(dir);
        const std::string zdir = zero.substr(0, zero.find_last_of("\\/"));
        mp::pty_spec rs = spec;
        rs.argv = {zero, "ssh", "box", "far"};
        rs.env.emplace_back("ZERO_SSH", argv[2]);
        rs.env.emplace_back("ZERO_FAKE_SSH_SHELL", sh);
        // the remote: its own server (ZERO_SOCKET), zero on its PATH
        rs.env.emplace_back("ZERO_SOCKET", mp::join_path(dir, "s.sock"));
        if (const char* path = std::getenv("PATH")) rs.env.emplace_back("PATH", zdir + ";" + path);
        auto pr = mp::native_pty::spawn(rs);
        if (!pr) return std::fprintf(stderr, "spawn failed\n"), 1;
        Term r{std::move(*pr)};
        r.pump(2000ms);
        r.type("echo far-$((5*5))\r");
        check(r.wait_for("far-25", 10s), "zero ssh: the remote window's shell answers");
        r.type("\x02");
        r.pump(300ms);
        r.type("d");
        bool ended = false;
        const auto end = std::chrono::steady_clock::now() + 6s;
        char buf[65536];
        while (!ended && std::chrono::steady_clock::now() < end) {
            auto n = r.pty.read_some(buf, sizeof buf);
            if (n && *n > 0) { r.seen.append(buf, *n); r.answer(); continue; }
            if ((n && *n == 0) || (!n && n.error().code != std::errc::operation_would_block)) ended = true;
            else std::this_thread::sleep_for(10ms);
        }
        check(ended, "zero ssh: ^B d detached from the remote and gave this terminal back");
        if (fails) std::fprintf(stderr, "---- zero ssh saw ----\n%s\n", printable(r.seen.substr(r.seen.size() > 4000 ? r.seen.size() - 4000 : 0)).c_str());
        // the remote's window is still there; end its server
        mp::process_spec ks;
        ks.argv = {zero, "kill-server"};
        ks.env = {{"ZERO_SOCKET", mp::join_path(dir, "s.sock")}};
        ks.stdout_to = ks.stderr_to = mp::stream_to::null;
        if (auto k = mp::native_process::spawn(ks))
            for (int i = 0; i < 300 && !k->reap(); ++i) std::this_thread::sleep_for(10ms);
    }
    return fails ? 1 : 0;
}
