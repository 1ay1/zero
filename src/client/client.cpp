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

#include <maya/style/terminal_colors.hpp>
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
constexpr std::uint64_t kHelperBase = std::uint64_t{1} << 40;  // and up: an opener, a copier

std::int64_t now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}



}  // namespace

/// zero's part of the client's host: its server connection and its own
/// effects. The terminal -- raw mode, keys as typed,
/// resizes, every byte out, giving it back -- is maya's (maya::shared_host,
/// which this extends): zero -> maya -> jaal.
class Zero {
public:
    using events = std::variant<FromServer, ServerLost>;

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
        auto s = cx.watch(sock_.handle().get(), maya::platform::interest::read, kSock);
        if (!s) { cx.stop(70); return; }
        sock_reg_.emplace(std::move(*s));
    }

    template <class Cx>
    void on_ready(Cx& cx, const maya::readiness& r) {
        char* const buf = buf_.get();
        if (r.token >= kHelperBase) return helper_ready(r.token);
        if (r.token != kSock) return;
        if (r.writable && !out_.empty()) flush_out();
        if (!r.readable && !r.hangup && !r.error) return;
        for (;;) {
            auto got = sock_.read_some(buf, kReadBuf, fds_);  // (a granted terminal rides along: DirectInput)
            if (!got && got.error().code == std::errc::operation_would_block) return;
            if (!got) { lost(cx, sys::describe("connection", got.error())); return; }
            const std::size_t n = *got;
            if (n == 0) { lost(cx, "connection closed"); return; }
            frames_.feed(std::string_view(buf, n));
            for (;;) {
                auto msg = frames_.next();
                if (!msg) { cx.emit(ServerLost{"corrupt data from server"}); return; }
                if (!*msg) break;
                heard_ = true;
                said_ = {};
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

    // ── direct input ───────────────────────────────────────────────────────
    // A tab of one pane: keys go straight to its shell's terminal, which the
    // server hands over (proto::WantDirect / DirectInput) -- one hop instead
    // of two per keystroke. The server grants it only once every key this
    // client sent through it has reached the shell, and until the answer
    // comes, keys wait here: so nothing is ever reordered. Splitting or
    // switching tabs ends it before the program hears of the change; a
    // shell not reading (its input full) sends the rest through the server.
    /// What shows another tab in this terminal, or changes the shape of the
    /// one shown: the keys after it are for what the server shows then.
    static bool moves(const proto::ClientMsg& m) {
        return std::holds_alternative<proto::SelectTab>(m) || std::holds_alternative<proto::NewTab>(m) ||
               std::holds_alternative<proto::Open>(m) || std::holds_alternative<proto::Close>(m) ||
               std::holds_alternative<proto::Cycle>(m) || std::holds_alternative<proto::Split>(m) ||
               std::holds_alternative<proto::CloseFrame>(m);
    }

    void handle(Send s) {
        sys::lat("c.send");
        // Waiting for the answer, and the tab is to change: that waits its
        // turn too -- behind the keys typed before it (the old tab's), ahead
        // of those typed after (the new one's). One round trip, once.
        if (asking_ && (!queued_.empty() || moves(s.msg))) {
            queued_.push_back(std::move(s.msg));
            return;
        }
        if (auto* in = std::get_if<proto::Input>(&s.msg)) {
            if (asking_) {  // (waiting for the answer: keys keep their order)
                held_ += in->bytes;
                return;
            }
            // A mirror (another terminal gave the tab its size): its keys go
            // through the server, which gives the tab this terminal's size
            // before the shell reads them -- straight in, they'd beat the
            // resize. (Back to direct once the size is here: asked anew, so
            // they can't overtake these.)
            if (!here_) {
                direct_.reset();
                send(s.msg);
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
        // the tab shown, or its shape, is about to change: keys after this go
        // through the server, behind it, until a one-frame tab's terminal is
        // granted again (Attached / TabShape ask) -- straight in, they'd be
        // typed into the tab just left
        if (moves(s.msg)) {
            direct_.reset();
            lost_at_ = std::chrono::steady_clock::now();
        }
        send(s.msg);
    }

    /// One frame to the server, on the loop: straight into the socket when
    /// it has room (always, but for a server that stopped reading), else
    /// queued behind what's waiting and sent as the socket drains -- the
    /// loop says when (interest::write). Never a wait, never out of order.
    void send(const proto::ClientMsg& m) {
        if (!heard_) wire::append_frame(said_, m);  // (kept until the server is heard: see lost)
        wire::append_frame(out_, m);
        flush_out();
    }
    /// The connection ended. Before the server said a word (it was restarting,
    /// or on its way out, as this terminal came: it never read who we are),
    /// nothing is lost: another is made and all that was said goes again, the
    /// terminal none the wiser. After that it's the program's to handle.
    template <class Cx>
    void lost(Cx& cx, std::string why) {
        while (!heard_ && !done_ && again_-- > 0) {
            sock_reg_.reset();
            watching_write_ = false;
            auto s = sys::connect_server(true);
            if (!s) break;
            sock_ = std::move(*s);
            frames_ = {};
            out_ = said_;
            out_off_ = 0;
            auto reg = watch_any_(sock_.handle().get(), maya::platform::interest::read, kSock);
            if (!reg) break;
            sock_reg_ = std::move(reg);
            flush_out();
            return;
        }
        cx.emit(ServerLost{std::move(why)});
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
            here_ = true;  // (until Sizing, right behind it, says otherwise)
            ask_direct();
        } else if (const auto* t = std::get_if<proto::TabShape>(&msg); t && t->tab == tab_) {
            split_ = t->split;
            direct_.reset();
            ask_direct();
        } else if (const auto* z = std::get_if<proto::Sizing>(&msg); z && z->tab == tab_) {
            const bool was = std::exchange(here_, z->here);
            if (here_ && !was && !direct_.valid()) ask_direct();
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
        if (fd.valid() && d.tab == tab_ && !split_ && here_) direct_ = std::move(fd);
        else lost_at_ = std::chrono::steady_clock::now();  // refused: not again right away
        // the keys that waited for the answer, in order: straight, or through the server
        std::string held = std::exchange(held_, {});
        if (!held.empty()) {
            if (direct_.valid()) direct(std::move(held));
            else send(proto::Input{std::move(held)});
        }
        // what waited behind those keys because it changes the tab: now, as it
        // came -- the keys after it through the server, behind it
        if (!queued_.empty()) {
            direct_.reset();
            lost_at_ = std::chrono::steady_clock::now();
            for (const auto& q : std::exchange(queued_, {})) send(q);
            return;
        }
        if (!direct_.valid() && d.tab != tab_) ask_direct();  // (the answer was for a tab left since)
    }
    /// A link clicked in a tab: the desktop opens it (xdg-open / open /
    /// the Windows shell), with its own session and no tty -- it can't touch
    /// this terminal. ZERO_OPENER overrides.
    void handle(OpenUrl o) {
        if (o.url.empty() || o.url.size() > 4096 || std::ranges::any_of(o.url, [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; })) return;
        const char* env = std::getenv("ZERO_OPENER");
        helper(env && *env ? std::vector<std::string>{env, o.url} : mp::opener_argv(o.url), {},
               true);  // (the browser it starts may be its own child, and stays when zero goes)
    }
    /// Copied text, onto this machine's own clipboard too (OSC 52 already
    /// went to the terminal): macOS's Terminal ignores OSC 52 and iTerm2
    /// does unless you allow it, so on a Mac pbcopy is what makes a copy a
    /// copy; conhost ignores OSC 52 too, so on Windows clip.exe does. Not
    /// over ssh (that's the remote machine's clipboard). The text goes down
    /// its stdin as it reads. ZERO_COPIER names another command (tests: a
    /// stand-in).
    void handle(Clipboard c) {
        if (!c.argv.empty() && !std::getenv("ZERO_COPIER")) {  // (wl-copy, xclip: they stay, to serve it)
            if (!c.text.empty()) helper(std::move(c.argv), std::move(c.text), true);
            return;
        }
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
    void helper(std::vector<std::string> argv, std::string input, bool outlives = false) {
        if (!watch_any_) return;
        maya::platform::process_spec spec;
        spec.argv = std::move(argv);
        spec.stdin_from = input.empty() ? maya::platform::stream_to::null : maya::platform::stream_to::pipe;
        spec.stdout_to = spec.stderr_to = maya::platform::stream_to::null;
        spec.new_session = true;
        spec.outlives = outlives;
        auto proc = maya::platform::native_process::spawn(spec);
        if (!proc) return;
        const std::uint64_t token = kHelperBase + 2 * next_helper_++;
        auto exit_reg = watch_any_(proc->exit_handle().get(), maya::platform::interest::read, token + 1);
        if (!exit_reg) return;  // (~process stops it; an opener goes on)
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
        const proto::Size sz = sys::tty_size(1);
        std::string out = !restore_.empty() ? restore_
                                            : "\x1b[?2026l\x1b[r\x1b[" + std::to_string(sz.rows) + ";1H\x1b[0m\x1b[2K";
        out += "\x1b[?5522l";  // (paste events, if a program had them on)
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
    std::string said_;             // every frame sent before the server said anything (lost)
    bool heard_ = false;           // ...it has
    int again_ = 20;               // connections made again before then, at most
    std::size_t out_off_ = 0;
    bool watching_write_ = false;
    mp::owned_handle direct_;      // the shown tab's shell's terminal (direct input), or none
    std::vector<mp::owned_handle> fds_;  // handles received, for the DirectInput frames they came with
    std::uint32_t tab_ = 0;        // the tab shown, as the server last said
    bool split_ = false;
    bool here_ = true;             // the tab has this terminal's size (Sizing): else keys go through the server
    bool asking_ = false;          // WantDirect sent, no answer yet: keys wait in held_
    std::string held_;
    std::vector<proto::ClientMsg> queued_;  // ...and behind them, from the first that changes the tab on
    std::chrono::steady_clock::time_point typed_at_{};
    std::chrono::steady_clock::time_point lost_at_{};  // direct input refused or given up: when
    wire::FrameReader<proto::ServerMsg> frames_;
    std::string farewell_;
    std::string restore_;  // the program's own goodbye bytes, if it sent any
    std::map<std::uint64_t, Helper> helpers_;  // openers and copiers, until the loop sees them exit
    std::uint64_t next_helper_ = 0;
    std::function<std::optional<Registration>(mp::native_handle, maya::platform::interest, std::uint64_t)> watch_any_;  // the loop's, once attached
    std::function<std::optional<Registration>(mp::native_handle, std::uint64_t)> watch_;  // the loop's, once attached
    std::vector<std::string> exec_;  // run this in the terminal next (the new zero: a restart, an upgrade)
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

/// The zero before this one passed its terminal on as it was -- raw, its
/// modes set, a scroll region, the bar -- for the next zero to carry on in
/// (an upgrade in place), and that one can't: the terminal goes back to the
/// shell as the shell had it, the cursor under what's shown.
void give_back(std::string_view token) {
    maya::SharedTty tty;
    if (!tty.open(0, 1, token)) return;
    const proto::Size sz = sys::tty_size(1);
    tty.release("\x1b[?2026l\x1b[r\x1b[" + std::to_string(std::max<int>(sz.rows, 1)) + ";1H\x1b[0m\x1b[2K");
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
                     "\x1b[2m[zero]\x1b[0m you're in zero already (window %s): ⌃A s shows every window, ⌃A c opens a tab.\n"
                     "       (to really run zero inside zero, set ZERO_NESTED=1)\n",
                     inside);
        return 1;
    }
    auto sock = sys::connect_server();  // (a server of another version hands over to this one: windows kept)
    if (!sock) {
        if (const char* t = std::getenv("ZERO_TTY"); t && *t) give_back(t);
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
        // "<keep rows> <in use> <version before> <typed, hex> <tab>" (an older zero says no tab)
        std::string_view s = r;
        const auto field = [&] {
            const auto sp = s.find(' ');
            std::string_view f = s.substr(0, sp);
            s = sp == std::string_view::npos ? std::string_view{} : s.substr(sp + 1);
            return f;
        };
        const auto keep = field(), in_use = field(), before = field(), typed = field(), tab = field();
        model.resume = true;
        std::from_chars(keep.data(), keep.data() + keep.size(), model.resume_keep);
        std::from_chars(tab.data(), tab.data() + tab.size(), model.resume_tab);
        model.resume_in_use = in_use != "0";
        model.resumed_from = before == "-" ? std::string{} : std::string(before);
        for (std::size_t i = 0; i + 1 < typed.size(); i += 2) {
            const auto nib = [](char c) { return c >= 'a' ? c - 'a' + 10 : c - '0'; };
            model.typed_hold += static_cast<char>(nib(typed[i]) << 4 | nib(typed[i + 1]));
        }
    }
    maya::platform::set_env("ZERO_RESUME", "");
    Settings::Report config;
    model.settings = Settings::load(&config);
    ui::use_palette(ui::zero_palette());
    model.prefix_forced = opt.prefix != 0;  // --prefix / ZERO_PREFIX beat the setting
    model.prefix = opt.prefix ? opt.prefix : model.settings.prefix();
    const std::string window = opt.window;
    model.welcome = window.empty() && opt.command.empty();
    // The very first zero: show every key once, so ⌃A ? needn't be known.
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
    if (full.cols < 10) full.cols = 80;  // (a terminal that hasn't said its size yet: Winch sets the real one)
    // Take the terminal -- inside the program: here zero only asks the
    // terminal its questions (where's the cursor, what can you do); the
    // answers arrive as input, and Client::update settles the window on them
    // (attach_settle). Nothing blocks before the loop runs.
    model.asking.on = true;
    model.asking.full = full;
    model.late_cpr_until = now_ms() + 5000;  // (answers that come later still aren't typing)
    {  // (the cursor last: when its answer is in, every answer is)
        namespace q = maya::replies;
        // (the graphics query is an APC: a terminal that knows none ignores it, the Linux console prints it)
        const char* te = std::getenv("TERM");
        const bool apc_safe = te && std::string_view(te) != "dumb" && !std::string_view(te).starts_with("linux");
        // Does this terminal draw a cluster whole? Ask the cursor, write a family emoji, ask again: two
        // cells further if it does (kitty clusters and says "unknown" to DECRQM 2027, so its word can't
        // be taken). The cursor is put back and the cells blanked: a blink on a line that's empty.
        model.asking.cprs = apc_safe ? 2 : 1;
        const std::string probe = apc_safe ? "\0337" + std::string(kAskTruecolor) + std::string(q::ask_cursor) + "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7" +
                                                  std::string(q::ask_cursor) + "\0338\033[6X"
                                            : std::string(q::ask_cursor);
        tty.write(std::string(q::ask_version) + q::ask_mode(2029) + q::ask_mode(1006) + q::ask_mode(2027) + q::ask_mode(5522) + (apc_safe ? std::string(q::ask_graphics) : std::string{}) +
                  // its own colours (OSC 10/11/4): what a program in a tab is told when it asks (proto::Colors)
                  (apc_safe ? maya::theme::terminal_colors_query() : std::string{}) +
                  probe);
    }

    proto::Hello& hello = model.asking.hello;
    hello.mode = proto::HelloMode::attach;
    hello.window = window;
    hello.create = opt.create;
    hello.history = opt.history;  // (0: all of it, inline)
    hello.fullscreen = model.settings.fullscreen();
    hello.live_view = model.settings.live_view();
    hello.command = opt.command.empty() ? model.settings.shell_command() : opt.command;
    hello.cwd = sys::current_dir();
    hello.place = terminal_place();
    if (const int um = sys::current_umask(); um >= 0) hello.umask = static_cast<std::uint16_t>(um);
    if (const char* t = std::getenv("TERM")) hello.term = t;
    hello.env = sys::terminal_env();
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
    model.config_stamp = config.problems.empty() ? config_stamp() : 0;  // (something's wrong in it: the first check says what)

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
    if (!host.exec().empty()) {  // on to the new zero, in this same terminal
        std::string token;
        if (host.keeps_terminal()) {
            // an upgrade in place: the terminal as it is (raw, its modes, its
            // screen, keys typed meanwhile still unread) goes to the new zero
            token = tty.pass_on();
            if (!token.empty()) maya::platform::set_env("ZERO_TTY", token);
            else tty.cooked();  // (Windows: this process stays under the next one, which takes the console anew -- as the shell had it, not raw)
        }
        auto r = mp::exec_replace(host.exec());
        if (host.keeps_terminal()) give_back(token);  // (no new zero to take it)
        std::fprintf(stderr, "zero: %s\n", sys::describe("exec " + host.exec().front(), r.error()).c_str());
        return 1;
    }
    return rc;
}

}  // namespace zero::client
