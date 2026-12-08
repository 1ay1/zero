// The client's host: the terminal (raw stdin, stdout) and the server socket.

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <deque>
#include <functional>
#include <memory>

#include <maya/terminal/replies.hpp>

#include "zero/client/client.hpp"
#include "zero/core/paths.hpp"
#include <toe/term/update.hpp>
#include "zero/sys/sys.hpp"
#include "zero/term/snapshot.hpp"

namespace zero::client {

namespace {

namespace mp = maya::platform;
using Registration = maya::platform::native_reactor::registration;
constexpr std::uint64_t kSock = maya::shared_host<>::kFirstExtToken;
constexpr std::uint64_t kProbeBase = kSock + 16;  // and up: machines being asked for their windows
constexpr std::uint64_t kHelperBase = std::uint64_t{1} << 40;  // and up: an opener, a copier

std::int64_t now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}



}  // namespace

std::string handle_path(const std::string& handle) {
    if (handle.empty() || paths::next_sep(handle) != handle.npos || handle.find('/') != handle.npos || handle.starts_with(".")) return {};
    std::string dir;
    if (const char* s = std::getenv("ZERO_SOCKET"); s && *s) dir = std::string(s) + ".handles";
    else dir = sys::join(sys::state_dir(), "handles");
    return sys::join(dir, handle);
}

/// zero's part of the client's host: its server connection, the machines it
/// asks about, and its own effects. The terminal -- raw mode, keys as typed,
/// resizes, every byte out, giving it back -- is maya's (maya::shared_host,
/// which this extends): zero -> maya -> jaal.
class Zero {
public:
    struct ProbeJob {
        std::string host;
        maya::platform::native_process proc;  // maya's (jaal's): its exit is a handle the loop watches
        std::optional<Registration> out_reg;   // (dropped at its EOF: a closed pipe stays readable)
        Registration exit_reg;
        std::string out;
    };

    using events = std::variant<FromServer, ServerLost, RemoteList>;

    explicit Zero(sys::Stream sock) : sock_{std::move(sock)} {}
    Zero(Zero&&) = default;
    Zero& operator=(Zero&&) = delete;
    ~Zero() = default;  // (descriptors received and never claimed close with fds_)

    template <class Cx>
    void attach(Cx& cx) {
        watch_any_ = [&cx](mp::native_handle h, maya::platform::interest what, std::uint64_t token) -> std::optional<Registration> {
            auto r = cx.watch(h, what, token);
            if (!r) return std::nullopt;
            return std::optional<Registration>(std::move(*r));
        };
        watch_ = [this](mp::native_handle h, std::uint64_t token) { return watch_any_(h, maya::platform::interest::read, token); };
        emit_ = [&cx](RemoteList r) { cx.emit(std::move(r)); };
        auto s = cx.watch(sock_.handle().get(), maya::platform::interest::read, kSock);
        if (!s) { cx.stop(70); return; }
        sock_reg_.emplace(std::move(*s));
    }

    template <class Cx>
    void on_ready(Cx& cx, const maya::readiness& r) {
        char* const buf = buf_.get();
        if (r.token >= kHelperBase) return helper_ready(r.token);
        if (r.token >= kProbeBase) return probe_ready(r.token);
        if (r.token != kSock) return;
        if (r.writable && !out_.empty()) flush_out();
        if (!r.readable && !r.hangup && !r.error) return;
        for (;;) {
            auto got = sock_.read_some(buf, kReadBuf, fds_);  // (a granted terminal rides along: DirectInput)
            if (!got && got.error().code == std::errc::operation_would_block) return;
            if (!got) { cx.emit(ServerLost{sys::describe("connection", got.error())}); return; }
            const std::size_t n = *got;
            if (n == 0) { cx.emit(ServerLost{"connection closed"}); return; }
            frames_.feed(std::string_view(buf, n));
            for (;;) {
                auto msg = frames_.next();
                if (!msg) { cx.emit(ServerLost{"corrupt data from server"}); return; }
                if (!*msg) break;
                if (const auto* d = std::get_if<proto::DirectInput>(&**msg)) {
                    took_direct(*d);  // the host's own business: the program never sees it
                    continue;
                }
                shown(**msg);  // (before the program hears it: keys after a switch never reach the old tab)
                cx.emit(FromServer{std::move(**msg), now_ms()});
                if (done_) return;
            }
            // drained: the loop is level-triggered, so if more comes it wakes
            // again -- no read just to hear EAGAIN (one syscall per keystroke)
            if (n < kReadBuf) return;
        }
    }

    // ── asking other machines for their windows (zero ls --tsv over ssh) ──
    // In the background: maya's process (jaal: fork/exec, its own session,
    // stdin from /dev/null, its output a non-blocking pipe), batch mode (it
    // can't prompt). Its output and its exit are both watched on the loop;
    // the program's timer (ProbeLate) stops one that takes too long. Nothing
    // here ever waits.
    void handle(Probe p) {
        if (!watch_) return;
        for (auto it = probes_.begin(); it != probes_.end(); ++it)
            if (it->second.host == p.host) {
                if (p.stop) finish_probe(it, true);
                return;  // (else: already asking)
            }
        if (p.stop) return;
        maya::platform::process_spec spec;
        spec.argv = probe_argv(p.host);
        spec.stdin_from = maya::platform::stream_to::null;
        spec.stdout_to = maya::platform::stream_to::pipe;
        spec.stderr_to = maya::platform::stream_to::null;
        spec.new_session = true;
        auto proc = maya::platform::native_process::spawn(spec);
        if (!proc) return emit_(RemoteList{p.host, {}, false});
        const auto out = proc->stdout_handle();
        const std::uint64_t token = kProbeBase + 2 * next_probe_++;
        auto out_reg = out ? watch_(out->get(), token) : std::nullopt;
        auto exit_reg = watch_(proc->exit_handle().get(), token + 1);
        if (!out_reg || !exit_reg) return emit_(RemoteList{p.host, {}, false});  // (~process stops it)
        probes_.emplace(token, ProbeJob{p.host, std::move(*proc), std::move(out_reg), std::move(*exit_reg), {}});
    }

    void probe_ready(std::uint64_t token) {
        const bool exited = (token - kProbeBase) % 2 == 1;
        auto it = probes_.find(exited ? token - 1 : token);
        if (it == probes_.end()) return;
        drain_probe(it->second);
        if (exited) {
            drain_probe(it->second);  // (what it wrote just before it went)
            finish_probe(it);
        }
    }

    void drain_probe(ProbeJob& q) {
        const auto out = q.proc.stdout_handle();
        if (!out || !q.out_reg) return;
        char* const buf = buf_.get();
        for (;;) {
            auto n = mp::read_some_from(*out, buf, kReadBuf);  // (never waits)
            if (n && *n > 0) {
                if (q.out.size() < (1u << 20)) q.out.append(buf, *n);
                continue;
            }
            if (n && *n == 0) q.out_reg.reset();  // its end: the exit says the rest
            return;
        }
    }

    /// The asking is over (it exited, or took too long: stopped, and its
    /// process object reaps it without waiting): say what came.
    void finish_probe(std::map<std::uint64_t, ProbeJob>::iterator it, bool late = false) {
        bool ok = false;
        if (!late)
            if (auto st = it->second.proc.reap()) ok = st->ok();
        if (late) (void)it->second.proc.stop(maya::platform::stop_mode::forceful, maya::platform::stop_scope::tree);
        emit_(RemoteList{it->second.host, std::move(it->second.out), ok});
        probes_.erase(it);
    }
    // ── direct input ───────────────────────────────────────────────────────
    // A tab of one pane: keys go straight to its shell's terminal, which the
    // server hands over (proto::WantDirect / DirectInput) -- one hop instead
    // of two per keystroke. The server grants it only once every key this
    // client sent through it has reached the shell, and until the answer
    // comes, keys wait here: so nothing is ever reordered. Splitting or
    // switching tabs ends it before the program hears of the change; a
    // shell not reading (its input full) sends the rest through the server.
    void handle(Send s) {
        sys::lat("c.send");
        if (auto* in = std::get_if<proto::Input>(&s.msg)) {
            if (asking_) {  // (waiting for the answer: keys keep their order)
                held_ += in->bytes;
                return;
            }
            if (direct_.valid()) return direct(std::move(in->bytes));
            // refused, or fell back after a full input: a moment later, ask again
            // (this key waits for the answer -- one round trip, once)
            if (std::chrono::steady_clock::now() - lost_at_ > std::chrono::seconds(1) && ask_direct()) {
                held_ += in->bytes;
                return;
            }
        }
        // what the frame shows is about to change: keys after this go through
        // the server, behind it, until the new buffer's terminal is granted
        if (std::holds_alternative<proto::ShowBuffer>(s.msg) || std::holds_alternative<proto::PutAway>(s.msg) ||
            std::holds_alternative<proto::Split>(s.msg) || std::holds_alternative<proto::CloseFrame>(s.msg))
            direct_.reset();
        send(s.msg);
    }

    /// One frame to the server, on the loop: straight into the socket when
    /// it has room (always, but for a server that stopped reading), else
    /// queued behind what's waiting and sent as the socket drains -- the
    /// loop says when (interest::write). Never a wait, never out of order.
    void send(const proto::ClientMsg& m) {
        wire::append_frame(out_, m);
        flush_out();
    }
    void flush_out() {
        while (out_off_ < out_.size()) {
            auto n = sock_.write_some(out_.data() + out_off_, out_.size() - out_off_);
            if (n && *n > 0) { out_off_ += *n; continue; }
            if (!n && n.error().code == std::errc::operation_would_block) break;
            out_.clear();  // gone: the read side says so (ServerLost)
            out_off_ = 0;
            break;
        }
        if (out_off_ == out_.size()) {
            out_.clear();
            out_off_ = 0;
        }
        const bool want = !out_.empty();
        if (want != watching_write_ && sock_reg_ &&
            sock_reg_->modify(want ? maya::platform::interest::read_write : maya::platform::interest::read))
            watching_write_ = want;
    }

    void direct(std::string bytes) {
        sys::lat("c.direct");
        std::size_t off = 0;
        while (off < bytes.size()) {
            auto n = mp::write_some_to(direct_.borrow(), bytes.data() + off, bytes.size() - off);
            if (n && *n > 0) { off += *n; continue; }
            break;  // full (or gone): the server takes the rest, and what follows
        }
        if (off < bytes.size()) {
            direct_.reset();
            lost_at_ = std::chrono::steady_clock::now();
            send(proto::Input{bytes.substr(off)});
            return;
        }
        // this terminal is the one typing: it's in charge of the tab's size
        const auto now = std::chrono::steady_clock::now();
        if (now - typed_at_ > std::chrono::milliseconds(500)) {
            typed_at_ = now;
            send(proto::Typed{});
        }
    }

    /// What the server said about the tab shown, as it passes to the program.
    void shown(const proto::ServerMsg& msg) {
        if (const auto* a = std::get_if<proto::Attached>(&msg)) {
            direct_.reset();  // another tab, or the same one again: ask anew
            tab_ = a->tab;
            split_ = a->split;
            ask_direct();
        } else if (const auto* t = std::get_if<proto::TabShape>(&msg); t && t->tab == tab_) {
            split_ = t->split;
            direct_.reset();
            ask_direct();
        }
    }

    bool ask_direct() {
        // (Where a terminal can't travel to us -- Windows -- keys always go
        // through the server: asking would only cost a round trip.)
        if (split_ || asking_ || !tab_ || !mp::can_pass_handles() || std::getenv("ZERO_NO_DIRECT")) return false;
        asking_ = true;
        send(proto::WantDirect{tab_});
        return true;
    }

    void took_direct(const proto::DirectInput& d) {
        mp::owned_handle fd;
        if (!fds_.empty()) {
            fd = std::move(fds_.front());
            fds_.erase(fds_.begin());
        }
        asking_ = false;
        if (fd.valid() && d.tab == tab_ && !split_) direct_ = std::move(fd);
        else lost_at_ = std::chrono::steady_clock::now();  // refused: not again right away
        // the keys that waited for the answer, in order: straight, or through the server
        std::string held = std::exchange(held_, {});
        if (!held.empty()) {
            if (direct_.valid()) direct(std::move(held));
            else send(proto::Input{std::move(held)});
        }
        if (!direct_.valid() && d.tab != tab_) ask_direct();  // (the answer was for a tab left since)
    }
    /// A link clicked in a tab: the desktop opens it (xdg-open / open /
    /// the Windows shell), with its own session and no tty -- it can't touch
    /// this terminal. ZERO_OPENER overrides.
    void handle(OpenUrl o) {
        if (o.url.empty() || o.url.size() > 4096 || o.url.find_first_of(std::string_view("\0\n\r", 3)) != std::string::npos) return;
        const char* env = std::getenv("ZERO_OPENER");
        helper(env && *env ? std::vector<std::string>{env, o.url} : mp::opener_argv(o.url), {});
    }
    /// Copied text, onto this machine's own clipboard too (OSC 52 already
    /// went to the terminal): macOS's Terminal ignores OSC 52 and iTerm2
    /// does unless you allow it, so on a Mac pbcopy is what makes a copy a
    /// copy; conhost ignores OSC 52 too, so on Windows clip.exe does. Not
    /// over ssh (that's the remote machine's clipboard). The text goes down
    /// its stdin as it reads. ZERO_COPIER names another command (tests: a
    /// stand-in).
    void handle(Clipboard c) {
        const char* env = std::getenv("ZERO_COPIER");
        std::string copier = env ? env : "";
        if (!env && !std::getenv("SSH_CONNECTION")) {
#if MAYA_OS_APPLE
            copier = "/usr/bin/pbcopy";
#elif MAYA_OS_WINDOWS
            // clip.exe reads its input in the console's code page (UTF-8
            // isn't one it takes), so it's only right for ASCII; PowerShell's
            // Set-Clipboard takes Unicode as it is.
            if (is_ascii(c.text)) copier = mp::find_program("clip.exe");
            if (copier.empty()) copier = mp::find_program("pwsh.exe").empty() ? "powershell.exe" : "pwsh.exe";
#endif
        }
        if (copier.empty() || c.text.empty() || c.text.size() > (64u << 20)) return;
        if (copier.ends_with("powershell.exe") || copier.ends_with("pwsh.exe"))
            helper({copier, "-NoProfile", "-NonInteractive", "-Command",
                    "[Console]::InputEncoding=[Text.Encoding]::UTF8; Set-Clipboard -Value ([Console]::In.ReadToEnd())"},
                   std::move(c.text));
        else
            helper({copier}, std::move(c.text));
    }
    static bool is_ascii(std::string_view s) {
        return std::ranges::all_of(s, [](char ch) { return static_cast<unsigned char>(ch) < 0x80; });
    }

    // ── helpers: a program run for zero (an opener, a copier) ─────────────────
    // maya's process (jaal): its own session, nothing of this terminal. Its
    // stdin (when it takes text) is written as it drains and its exit is
    // reaped when the loop sees it: the loop never waits on one.
    struct Helper {
        maya::platform::native_process proc;
        std::optional<Registration> in_reg;
        Registration exit_reg;
        std::string in;
        std::size_t in_off = 0;
    };
    void helper(std::vector<std::string> argv, std::string input) {
        if (!watch_any_) return;
        maya::platform::process_spec spec;
        spec.argv = std::move(argv);
        spec.stdin_from = input.empty() ? maya::platform::stream_to::null : maya::platform::stream_to::pipe;
        spec.stdout_to = spec.stderr_to = maya::platform::stream_to::null;
        spec.new_session = true;
        auto proc = maya::platform::native_process::spawn(spec);
        if (!proc) return;
        const std::uint64_t token = kHelperBase + 2 * next_helper_++;
        auto exit_reg = watch_any_(proc->exit_handle().get(), maya::platform::interest::read, token + 1);
        if (!exit_reg) return;  // (~process stops it)
        Helper h{std::move(*proc), std::nullopt, std::move(*exit_reg), std::move(input), 0};
        if (!h.in.empty()) {
            const auto in = h.proc.stdin_handle();
            if (!in) return;
            h.in_reg = watch_any_(in->get(), maya::platform::interest::write, token);
            if (!h.in_reg) return;
        }
        helpers_.emplace(token, std::move(h));
    }
    void helper_ready(std::uint64_t token) {
        const bool exited = (token - kHelperBase) % 2 == 1;
        auto it = helpers_.find(exited ? token - 1 : token);
        if (it == helpers_.end()) return;
        Helper& h = it->second;
        if (exited) {
            (void)h.proc.reap();
            helpers_.erase(it);
            return;
        }
        const auto in = h.proc.stdin_handle();
        while (in && h.in_off < h.in.size()) {
            auto n = mp::write_some_to(*in, h.in.data() + h.in_off, h.in.size() - h.in_off);
            if (n && *n > 0) { h.in_off += *n; continue; }
            if (!n && n.error().code == std::errc::operation_would_block) return;  // more when it drains
            break;  // it stopped reading: give up on the rest
        }
        h.in_reg.reset();
        h.proc.close_stdin();  // all of it: EOF, and it copies
    }
    void handle(Remember r) {
        (void)sys::write_private(r.path, r.text);
    }
    void handle(Farewell f) {
        farewell_ = std::move(f.text);
        if (!f.restore.empty()) restore_ = std::move(f.restore);
        exec_ = std::move(f.exec);
        keep_ = f.keep && !exec_.empty();
        done_ = true;
    }
    /// An upgrade in place: the terminal goes to the next zero exactly as it
    /// is (maya's release() then gives nothing back, says nothing).
    [[nodiscard]] bool keeps_terminal() const noexcept { return keep_; }

    /// What zero says last, before maya gives the terminal back (every mode
    /// reset, reports swallowed, cooked mode): drop zero's scroll region,
    /// clear the bar row, and leave the cursor where the shell's prompt goes
    /// (right under the content when the program said where that is; else
    /// the last row). Every way out comes here: detach, server gone, a signal.
    std::string goodbye() {
        for (auto& [_, q] : probes_)  // still asking somewhere: stop (each reaped by its process, never waited for)
            (void)q.proc.stop(maya::platform::stop_mode::forceful, maya::platform::stop_scope::tree);
        probes_.clear();
        const proto::Size sz = sys::tty_size(1);
        std::string out = !restore_.empty() ? restore_
                                            : "\x1b[?2026l\x1b[r\x1b[" + std::to_string(sz.rows) + ";1H\x1b[0m\x1b[2K";
        out += "\x1b]7777;zero;off\x1b\\";  // a zero outside (we were nested in its tab): we're gone
        return out;
    }
    /// The terminal is the shell's again: say why zero left, if it did.
    void after_release() {
        if (!farewell_.empty()) std::fprintf(stderr, "\x1b[2m[zero]\x1b[0m %s\r\n", farewell_.c_str());
    }

private:
    sys::Stream sock_;
    // Read scratch, allocated once and never zero-filled. As a local array,
    // C++26 (erroneous behaviour) would memset all 64 KiB on every wake --
    // the largest cost of a keystroke's echo.
    static constexpr std::size_t kReadBuf = 64 * 1024;
    std::unique_ptr<char[]> buf_ = std::make_unique_for_overwrite<char[]>(kReadBuf);
    std::optional<Registration> sock_reg_;
    std::string out_;              // frames for the server the socket had no room for yet
    std::size_t out_off_ = 0;
    bool watching_write_ = false;
    mp::owned_handle direct_;      // the shown tab's shell's terminal (direct input), or none
    std::vector<mp::owned_handle> fds_;  // handles received, for the DirectInput frames they came with
    std::uint32_t tab_ = 0;        // the tab shown, as the server last said
    bool split_ = false;
    bool asking_ = false;          // WantDirect sent, no answer yet: keys wait in held_
    std::string held_;
    std::chrono::steady_clock::time_point typed_at_{};
    std::chrono::steady_clock::time_point lost_at_{};  // direct input refused or given up: when
    wire::FrameReader<proto::ServerMsg> frames_;
    std::string farewell_;
    std::string restore_;  // the program's own goodbye bytes, if it sent any
    std::map<std::uint64_t, ProbeJob> probes_;
    std::uint64_t next_probe_ = 0;
    std::map<std::uint64_t, Helper> helpers_;  // openers and copiers, until the loop sees them exit
    std::uint64_t next_helper_ = 0;
    std::function<std::optional<Registration>(mp::native_handle, maya::platform::interest, std::uint64_t)> watch_any_;  // the loop's, once attached
    std::function<std::optional<Registration>(mp::native_handle, std::uint64_t)> watch_;  // the loop's, once attached
    std::function<void(RemoteList)> emit_;
    std::vector<std::string> exec_;  // run this in the terminal next (going to another machine; an upgrade)
    bool keep_ = false;              // ...in this terminal as it is (an upgrade in place)

public:
    [[nodiscard]] const std::vector<std::string>& exec() const noexcept { return exec_; }

private:
    bool done_ = false;
};

namespace {
/// Which terminal this is, as steadily as the terminal says: the window or
/// pane id its emulator exports (each survives a shell restarting in it, and
/// several come back across an emulator's session restore), else the tty.
/// Over ssh, the client side's address and port name the connection.
std::string terminal_place() {
    const auto env = [](const char* k) -> std::string {
        const char* v = std::getenv(k);
        return v && *v ? std::string(v) : std::string{};
    };
    std::string p;
    if (const auto v = env("KITTY_WINDOW_ID"); !v.empty()) p = "kitty:" + env("KITTY_PID") + ":" + v;
    else if (const auto v = env("WEZTERM_PANE"); !v.empty()) p = "wezterm:" + v;
    else if (const auto v = env("WT_SESSION"); !v.empty()) p = "wt:" + v;
    else if (const auto v = env("ITERM_SESSION_ID"); !v.empty()) p = "iterm:" + v;
    else if (const auto v = env("TERM_SESSION_ID"); !v.empty()) p = "apple:" + v;
    else if (const auto v = env("ALACRITTY_WINDOW_ID"); !v.empty()) p = "alacritty:" + v;
    else if (const auto v = env("WINDOWID"); !v.empty()) p = "x11:" + v;
    else if (const auto v = sys::tty_name(0); !v.empty()) p = "tty:" + v;
    if (const auto ssh = env("SSH_CONNECTION"); !ssh.empty()) p = "ssh:" + ssh.substr(0, ssh.find(' ')) + "|" + p;
    return p;
}
}  // namespace

int attach(const AttachOptions& opt) {
    if (!sys::is_terminal(0) || !sys::is_terminal(1)) {
        std::fprintf(stderr, "zero: attach needs a terminal (stdin and stdout must be a tty)\n");
        return 1;
    }
    if (const char* inside = std::getenv("ZERO_WINDOW"); inside && *inside && !std::getenv("ZERO_NESTED")) {
        // zero inside zero on the same machine: a second bar, a second
        // prefix fighting the first -- never what you want. Point at what is.
        std::fprintf(stderr,
                     "\x1b[2m[zero]\x1b[0m you're in zero already (window %s): ⌃B s shows every window, ⌃B c opens a tab.\n"
                     "       (to really run zero inside zero, set ZERO_NESTED=1)\n",
                     inside);
        return 1;
    }
    auto sock = sys::connect_server();  // (a server of another version hands over to this one: windows kept)
    if (!sock) {
        std::fprintf(stderr, "zero: %s\n", sock.error().c_str());
        return 1;
    }

    // The terminal is maya's: raw, rescued on a crash, handed back clean.
    // A helper that stops reading its stdin (a copier) is an error, not death.
    // (Children start with every signal at its default: jaal's spawn.)
    mp::log_crashes("zero");
    maya::SharedTty tty;
    // An upgrade in place: the zero before handed this terminal over as it
    // was (ZERO_TTY), and said where things stand (ZERO_RESUME).
    std::string passed;
    if (const char* t = std::getenv("ZERO_TTY"); t && *t) passed = t;
    maya::platform::set_env("ZERO_TTY", "");
    if (!(passed.empty() ? tty.open() : tty.open(0, 1, passed))) {
        std::fprintf(stderr, "zero: couldn't put the terminal in raw mode\n");
        return 1;
    }

    Client::Model model;
    model.version = opt.version;
    if (const char* r = std::getenv("ZERO_RESUME"); r && *r && !opt.window.empty()) {
        // "<keep rows> <in use> <version before> <typed, hex>"
        std::string_view s = r;
        const auto field = [&] {
            const auto sp = s.find(' ');
            std::string_view f = s.substr(0, sp);
            s = sp == std::string_view::npos ? std::string_view{} : s.substr(sp + 1);
            return f;
        };
        const auto keep = field(), in_use = field(), before = field(), typed = field();
        model.resume = true;
        std::from_chars(keep.data(), keep.data() + keep.size(), model.resume_keep);
        model.resume_in_use = in_use != "0";
        model.resumed_from = before == "-" ? std::string{} : std::string(before);
        for (std::size_t i = 0; i + 1 < typed.size(); i += 2) {
            const auto nib = [](char c) { return c >= 'a' ? c - 'a' + 10 : c - '0'; };
            model.typed_hold += static_cast<char>(nib(typed[i]) << 4 | nib(typed[i + 1]));
        }
    }
    maya::platform::set_env("ZERO_RESUME", "");
    model.settings = Settings::load();
    model.theme_shown = model.settings.theme();  // zero wears its theme from the first frame
    ui::use_palette(ui::palette_of(model.theme_shown));
    model.prefix_forced = opt.prefix != 0;  // --prefix / ZERO_PREFIX beat the setting
    model.prefix = opt.prefix ? opt.prefix : model.settings.prefix();
    // A resume token (zero ssh coming back after a drop): the window it last
    // showed wins -- you may have switched since you first connected.
    std::string window = opt.window;
    model.handle_path = handle_path(opt.handle);
    if (!model.handle_path.empty())
        if (FILE* f = std::fopen(model.handle_path.c_str(), "r")) {
            char buf[256];
            const std::size_t n = std::fread(buf, 1, sizeof buf, f);
            std::fclose(f);
            if (n > 0) window.assign(buf, n);
        }
    model.welcome = window.empty() && opt.command.empty();
    // The very first zero: show every key once, so ⌃B ? needn't be known.
    // A file next to zero's state remembers it was shown. ZERO_NO_TOUR=1
    // skips it (tests, demos and benchmarks drive zero with keys).
    if (const char* no = std::getenv("ZERO_NO_TOUR"); !(no && *no == '1')) {
        if (const char* s = std::getenv("ZERO_SOCKET"); s && *s) model.tour_path = std::string(s) + ".toured";
        else model.tour_path = sys::join(sys::state_dir(), "toured");
        if (!model.tour_path.empty() && mp::path_exists(model.tour_path)) model.tour_path.clear();
    }
    const auto tsz = tty.size();
    proto::Size full{static_cast<std::uint16_t>(tsz.cols), static_cast<std::uint16_t>(tsz.rows)};
    if (full.rows < 4) full.rows = 24;
    // Take the terminal -- inside the program: here zero only asks the
    // terminal its questions (where's the cursor, what can you do); the
    // answers arrive as input, and Client::update settles the window on them
    // (attach_settle). Nothing blocks before the loop runs.
    model.asking.on = true;
    model.asking.full = full;
    model.late_cpr_until = now_ms() + 5000;  // (answers that come later still aren't typing)
    {  // (the cursor last: when its answer is in, every answer is)
        namespace q = maya::replies;
        tty.write(std::string(q::ask_version) + q::ask_mode(2029) + q::ask_mode(1006) + std::string(q::ask_cursor));
    }

    proto::Hello& hello = model.asking.hello;
    hello.mode = proto::HelloMode::attach;
    hello.window = window;
    hello.create = opt.create;
    hello.history = opt.history;  // (0: all of it, inline)
    hello.fullscreen = model.settings.fullscreen();
    hello.command = opt.command.empty() ? model.settings.shell_command() : opt.command;
    hello.cwd = sys::current_dir();
    hello.place = terminal_place();
    if (const char* t = std::getenv("TERM")) hello.term = t;
    // Windows has no TERM: what's on the other side is a VT terminal
    // (Windows Terminal, conhost with VT on, mintty, WezTerm...). Say what
    // every one of them is: an xterm with 256 colours and true colour.
    if (hello.term.empty() && maya::platform::os == maya::platform::Os::Windows) hello.term = "xterm-256color";
    if (const char* t = std::getenv("COLORTERM")) hello.colorterm = t;
    if (hello.colorterm.empty() && maya::platform::os == maya::platform::Os::Windows) hello.colorterm = "truecolor";
    {
        const char* tp = std::getenv("TERM_PROGRAM");
        ui::set_colors_256(ui::wants_256(tp ? tp : "", hello.colorterm));
    }

    const std::string term = hello.term;
    model.notify_style = term == "xterm-kitty" ? "99" : term.starts_with("foot") ? "777" : "9";
    model.config_stamp = config_stamp();

    maya::shared_host<Zero> host{tty, Zero{std::move(*sock)}};
    maya::run_options ro;
    ro.default_signal_exit = true;
    // stderr is your terminal: nothing of zero's own may land on it (a slow
    // frame is worth knowing about, in the log you asked for, not your shell)
    ro.kernel.slow = [](std::string_view leaf, std::size_t, std::chrono::nanoseconds took) {
        if (const char* p = std::getenv("ZERO_SLOW_LOG"))
            if (FILE* f = std::fopen(p, "a")) {
                std::fprintf(f, "slow update: %.*s took %.1f ms\n", static_cast<int>(leaf.size()), leaf.data(),
                             std::chrono::duration<double, std::milli>(took).count());
                std::fclose(f);
            }
    };
    maya::durable<Client> d;
    d.resume = std::move(model);
    d.resume_cmd = Client::Cmd::after("probe-end", std::chrono::milliseconds(400), ProbeEnd{});  // a terminal that doesn't answer
    const int rc = maya::run_on<Client>(host, std::move(ro), std::move(d));
    if (!host.exec().empty()) {  // on to another machine, or the new zero, in this same terminal
        if (host.keeps_terminal()) {
            // an upgrade in place: the terminal as it is (raw, its modes, its
            // screen, keys typed meanwhile still unread) goes to the new zero
            const std::string token = tty.pass_on();
            if (!token.empty()) maya::platform::set_env("ZERO_TTY", token);
        }
        auto r = mp::exec_replace(host.exec());
        std::fprintf(stderr, "zero: %s\n", sys::describe("exec " + host.exec().front(), r.error()).c_str());
        return 1;
    }
    return rc;
}

}  // namespace zero::client
