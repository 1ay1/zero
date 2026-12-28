// The server's host: every handle lives here. The listening socket, client
// connections (handshake, framing, buffered writes with backpressure) and
// the tabs' terminals -- all maya's (local sockets, ptys), so the same code
// runs on Linux, macOS and Windows.

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <system_error>
#include <thread>

#include "zero/server/server.hpp"

#if !MAYA_OS_WINDOWS
#include <cerrno>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace zero::server {

namespace {

namespace mp = maya::platform;
using maya::readiness;
using Registration = mp::native_reactor::registration;

constexpr std::uint64_t kListen = 1;
constexpr std::uint64_t kClientBit = 1ull << 32;
constexpr std::uint64_t kPtyBit = 2ull << 32;     // a terminal's output (and, where it's one handle, its input)
constexpr std::uint64_t kPtyInBit = 4ull << 32;   // a terminal's input, where it's a handle of its own (ConPTY)
constexpr std::size_t kPauseAt = 1u << 20;    // pause a pty when a client lags by 1 MiB
constexpr std::size_t kResumeAt = 256u << 10;  // ...and resume once it's under 256 KiB
constexpr std::size_t kPtyOutMax = 64u << 20;  // keys waiting for a shell that isn't reading: no more than this
constexpr std::size_t kClientOutMax = 256u << 20;  // output owed to a client that isn't reading: past this it's dropped (it comes back, resynced)
constexpr std::size_t kBehindAt = 256u << 10;  // owed this much for half a second, taking less than 1 MB/s: stuck (a phone on a slow link; a local terminal takes tens of MB/s)
constexpr std::size_t kLateAt = 16u << 10;     // this much still unread when more comes: late -- a mirror's next picture waits
constexpr std::int64_t kFgSampleMs = 250;  // a printing tab's foreground job, looked up at most this often (FgTick covers a quiet one)

std::int64_t now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

/// An absolute path to a regular file the owner may execute.
bool runnable(const std::string& exe) {
    if (exe.empty() || exe.find('\0') != exe.npos) return false;
    std::error_code ec;
    const std::filesystem::path p{exe};
    if (!p.is_absolute()) return false;
    const auto st = std::filesystem::status(p, ec);
    if (ec || !std::filesystem::is_regular_file(st)) return false;
#if MAYA_OS_WINDOWS
    return true;  // (no execute bit there)
#else
    return (st.permissions() & std::filesystem::perms::owner_exec) != std::filesystem::perms::none;
#endif
}

/// Does `exe` start at all? Asked before a hand-off, while there's a way
/// back: after exec there is none, and a binary that dies at once (another
/// architecture, cut short, a library missing) takes every shell with it.
/// It's run once as `exe version` (every zero has it: it prints and ends),
/// its output thrown away, for 8 s at most: a machine under load, a cold
/// disk (the terminal that asked waits 25: sys::hand_over).
bool starts(const std::string& exe) {
    if (!runnable(exe)) return false;
#if MAYA_OS_WINDOWS
    // (no exec there, but this server ends once the next one is started: the same question)
    maya::platform::process_spec spec;
    spec.argv = {exe, "version"};
    spec.stdout_to = spec.stderr_to = maya::platform::stream_to::null;
    auto proc = maya::platform::native_process::spawn(spec);
    if (!proc) return false;
    auto wait = maya::platform::native_reactor::create();
    if (!wait) return true;  // (couldn't ask: what was checked above stands)
    auto reg = wait->watch(proc->exit_handle().get(), mp::interest::read, 1);
    if (!reg) return true;
    if (auto r = wait->wait(std::chrono::seconds(8)); !r || r->timeout) return false;  // it hangs: not one to become (~process stops it)
    const auto st = proc->reap();
    return st && st->ok();
#else
    if (::access(exe.c_str(), X_OK) != 0) return false;
    char* const argv[] = {const_cast<char*>(exe.c_str()), const_cast<char*>("version"), nullptr};
    const pid_t pid = ::fork();
    if (pid < 0) return true;  // (couldn't ask: what was checked above stands)
    if (pid == 0) {
        // (the child: system calls only from here to exec, nothing allocated)
        const int null = ::open("/dev/null", O_RDWR);
        if (null >= 0) {
            for (int fd = 0; fd < 3; ++fd) (void)::dup2(null, fd);
            if (null > 2) ::close(null);
        }
        ::execv(argv[0], argv);
        ::_exit(127);
    }
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    for (;;) {
        int st = 0;
        const pid_t r = ::waitpid(pid, &st, WNOHANG);
        if (r == pid) return WIFEXITED(st) && WEXITSTATUS(st) == 0;
        if (r < 0 && errno != EINTR) return true;  // (not ours to wait for: as above)
        if (std::chrono::steady_clock::now() >= until) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ::kill(pid, SIGKILL);  // it hangs: not one to become
    while (::waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
    return false;
#endif
}

bool would_block(const auto& r) { return !r && r.error().code == std::errc::operation_would_block; }

/// ZERO_TRACE_START: a step of starting up (or handing over), with the wall
/// clock to the microsecond -- the two sides of an exec line up in the log.
void trace_step(const char* what) {
    static const bool on = std::getenv("ZERO_TRACE_START") != nullptr;
    if (!on) return;
    using namespace std::chrono;
    const auto us = duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
    std::fprintf(stderr, "zero: [%lld.%03lld] %s\n", static_cast<long long>(us / 1000 % 100000), static_cast<long long>(us % 1000), what);
}

/// Where the server keeps its windows between runs: zero's state dir's
/// `state`, or next to $ZERO_SOCKET when set (so tests and second servers
/// keep their own). Empty: don't persist.
std::string state_path() {
    if (const char* e = std::getenv("ZERO_STATE"); e) return e;  // "" turns it off
    if (const char* s = std::getenv("ZERO_SOCKET"); s && *s) return std::string(s) + ".state";
    return sys::join(sys::state_dir(), "state");
}

/// Where a hand-off is written for the zero that comes next, where it can't
/// travel in memory across exec (Windows).
std::string handoff_path() {
    if (const char* s = std::getenv("ZERO_SOCKET"); s && *s) return std::string(s) + ".handoff";
    return sys::join(sys::state_dir(), "handoff");
}

std::string handshake_bytes() { return proto::greeting(); }

}  // namespace

class Host {
public:
    using event_type = std::variant<Accepted, FromClient, ClientGone, PtyData, PtyClosed, Foreground, HandoffAsked, HandoffFailed>;
    using Cx = maya::host_context<Host>;

    explicit Host(sys::Listener listen) : listen_{std::move(listen)} {}

    void attach(Cx& cx) {
        cx_ = &cx;
        auto reg = cx.watch(listen_.handle().get(), mp::interest::read, kListen);
        if (!reg) { cx.stop(70); return; }
        listen_reg_.emplace(std::move(*reg));
        // shells started before the loop ran (windows brought back at start)
        for (auto& [id, p] : ptys_)
            if (!p.reg && !p.paused) watch_pty(id, p);
    }

    void on_ready(Cx& cx, const readiness& r) {
        if (r.token == kListen) return accept_all(cx);
        const std::uint32_t id = static_cast<std::uint32_t>(r.token);
        if (r.token & kPtyInBit) {
            if (auto it = ptys_.find(TabId{id}); it != ptys_.end() && (r.writable || r.hangup || r.error))
                flush_pty(it->second);
            return;
        }
        if (r.token & kPtyBit) return pty_ready(cx, TabId{id}, r);
        if (r.token & kClientBit) return client_ready(cx, ClientId{id}, r);
    }

    // (No children to reap: a tab's shell is started detached -- init's on
    // POSIX -- and its end is its terminal's.)
    void on_signal(Cx&, maya::sig) {}

    // ── effects ─────────────────────────────────────────────────────────

    std::optional<Server::Msg> handle(ToClient t) {
        auto it = conns_.find(t.id);
        if (it == conns_.end()) return std::nullopt;
        Conn& c = it->second;
        c.tab = t.tab;
        const std::size_t before = c.pending() + sys::unread(c.s);  // (what it hasn't read of what it was sent)
        c.out.append(t.frames);
        flush(c);
        if (c.pending() > kClientOutMax) {  // not reading, and everything pauses for it already: let it go
            // (ClientGone as the answer, folded after this: an event handed in
            // from inside the fold would cost the rest of the batch -- see SampleFg)
            const TabId sid = c.tab;
            conns_.erase(it);
            maybe_resume(sid);
            if (cx_) listen_again(*cx_);
            return Server::Msg{ClientGone{t.id}};
        }
        // A lagging client slows whatever is producing right now (a pane of
        // a split tab has its own pty): that pty pauses until it catches up.
        // Not for one that only looks on: nothing waits for that.
        if (t.onlooker) {
            if (!c.slows.empty()) {
                c.slows.clear();
                maybe_resume(t.tab);
            }
        } else if (c.pending() > kPauseAt) {
            const TabId src = t.from ? t.from : t.tab;
            set_paused(src, true);
            c.slows.insert(src);
            // (and the program hears it now: one that only looks on is let go
            // of, and the shell runs on -- not half a second later)
            if (!c.stuck) {
                c.late = c.stuck = true;
                return Server::Msg{ClientLag{t.id, true, true}};
            }
        }
        // Late or stuck, or neither any more: the program hears it, as the
        // answer. (A late one is asked after with empty frames, every tick.)
        if (auto l = stuck(t.id, c)) return Server::Msg{*l};
        if (!c.late && before > kLateAt) {
            c.late = true;
            return Server::Msg{ClientLag{t.id, true}};
        }
        if (c.late && t.frames.empty() && before <= kLateAt) {
            c.late = c.stuck = false;
            return Server::Msg{ClientLag{t.id, false}};
        }
        return std::nullopt;
    }

    void handle(DropClient d) {
        auto it = conns_.find(d.id);
        if (it == conns_.end()) return;
        it->second.closing = true;
        flush(it->second);
        if (it->second.pending() == 0) conns_.erase(it);
    }

    /// The tab's shell's terminal to a client, with the frame that says so
    /// (the handle rides with its first byte, where the OS can pass one).
    /// Only when nothing is queued for that shell (the client's earlier keys
    /// must reach it first) nor for that client (the frame must go out in
    /// order); else the frame goes alone -- refused, and the client keeps
    /// sending its keys through us.
    void handle(GiveInput g) {
        const auto ct = conns_.find(g.client);
        if (ct == conns_.end()) return;
        Conn& c = ct->second;
        const auto pt = ptys_.find(g.tab);
        const auto refuse = [&] {
            c.out.append(g.frame);  // the answer, without the terminal
            flush(c);
        };
        if (!mp::can_pass_handles() || pt == ptys_.end() || !pt->second.term || c.pending() > 0
            || !pt->second.idle() || pt->second.paused)
            return refuse();
        auto n = c.s.send_with(pt->second.term->input(), g.frame.data(), g.frame.size());
        if (!n || *n == 0) return refuse();  // nothing went
        if (*n < g.frame.size()) {           // the rest of the frame, as any bytes
            c.out.append(g.frame, *n);
            flush(c);
        }
    }

    void handle(ToPty t) {
        sys::lat("s.topty");
        auto it = ptys_.find(t.id);
        if (it == ptys_.end()) return;
        Pty& p = it->second;
        // (what a shell that isn't reading can be owed is bounded: a client
        // that keeps pasting at a stopped program mustn't grow the server)
        // -- whole or not at all: half a paste would leave its end unsaid
        // (bracketed paste), or half a character)
        if (p.idle() || p.out.size() - p.out_off + t.bytes.size() <= kPtyOutMax) p.out.append(t.bytes);
        flush_pty(p);
    }

    sys::PixelSize cell_;  // the cell last told (SizePty), for shells that start after it

    void handle(SizePty s) {
        if (auto it = ptys_.find(s.id); it != ptys_.end() && it->second.term) {
            (void)it->second.term->resize(s.size.cols, s.size.rows);
            if (s.cell_w > 0 && s.cell_h > 0) cell_ = {s.cell_w, s.cell_h};
            sys::set_pty_pixels(*it->second.term, s.size.cols, s.size.rows, {s.cell_w, s.cell_h});
        }
    }

    Server::Msg handle(Spawn s) {
        auto sp = sys::spawn_pty(s.spec);
        if (!sp) return SpawnFailed{s.id, sp.error()};
        Pty& p = ptys_[s.id];
        p.term.emplace(std::move(*sp));
        sys::set_pty_pixels(*p.term, s.spec.size.cols, s.spec.size.rows, cell_);  // (a new shell in a terminal whose cell is known)
        watch_pty(s.id, p);
        return Spawned{s.id, static_cast<sys::Pid>(p.term->id())};
    }

    void handle(Persist p) {
        if (const std::string sp = state_path(); !sp.empty() && p.write) (void)sys::write_private(sp, p.bytes);
        if (p.closing) {
            // The server is ending (no tabs left, or `zero kill-server`): from
            // now on it answers nobody. A `zero` arriving this moment finds no
            // server and starts the next one -- never one that's going (it
            // would be dropped), and nothing of this one lands after it.
            listen_reg_.reset();
            listen_.close();
            if (!handed_off_)
                if (auto path = sys::socket_path()) mp::remove_socket_path(*path);
            handed_off_ = true;  // (the path is the next server's: release() leaves it be)
            // The lock goes once the last save is down: here, or -- one is still
            // being written, "nothing left" follows it -- with this process. A
            // server that read the file before then would bring back what you
            // closed, and have its own save written over.
            if (p.write) sys::release_server_lock();
        }
    }

    // Every so often, every terminal: a command that prints nothing is
    // still what the tab runs. The job is one question to the OS; its folder
    // is read only when the job changed (or now and then, a cd).
    // (Answered through the sink, a turn later, not with an event: this runs
    // inside the fold, and an event handed in from here starts another fold
    // over the batch this one is still going through -- the rest of it is lost.)
    void handle(WriteFile f) { (void)sys::write_private(f.path, f.bytes); }

    void handle(SampleFg, maya::Sink<Server::Msg> to) {
        struct Later {
            maya::Sink<Server::Msg>& to;
            void emit(Foreground f) { (void)to.send(Server::Msg{std::move(f)}); }
        } later{to};
        for (auto& [id, p] : ptys_) sample(later, id, p, true);
        for (auto& [id, c] : conns_)
            if (auto l = stuck(id, c)) (void)to.send(Server::Msg{*l});
    }

    template <class C, class P>  // (P: Pty, declared below)
    void sample(C& cx, TabId id, P& p, bool slow) {
        if (!p.term) return;
        const std::uint64_t fg = p.term->foreground();
        if (fg != p.fg || p.cwd_age++ > (slow ? 4 : 32)) {
            p.fg = fg;
            p.cwd_age = 0;
            std::string cwd = mp::process_cwd(fg);
            std::string name = mp::process_name(fg);
            if (name != p.fg_name || cwd != p.fg_cwd) {
                p.fg_name = name;
                p.fg_cwd = cwd;
                cx.emit(Foreground{id, std::move(name), std::move(cwd)});
            }
        }
    }

    /// A shell handed over by the zero before this one (same process,
    /// exec'd): its terminal is ours to watch now.
    void handle(Adopt a) {
        auto t = sys::adopt_pty(a.fd, a.pid);
        if (!t) {
            std::fprintf(stderr, "zero: %s\n", t.error().c_str());
            return;
        }
        Pty& p = ptys_[a.id];
        p.term.emplace(std::move(*t));
        p.out = std::move(a.pending);  // keys the zero before had yet to give it: first
        p.out_off = 0;
        watch_pty(a.id, p);
        if (held(a.id)) set_paused(a.id, true);  // (its window's terminal is still coming back)
        if (!p.idle()) flush_pty(p);
    }

    /// A restart is under way: the shells' output waits in their terminals
    /// (read by the zero that comes up, whole) -- nothing half-shown. Only the
    /// shells of a window a terminal is coming back to (or all, from a zero
    /// that didn't say which): the others go on at once.
    void handle(HoldPtys h) {
        if (h.on) {
            if (h.tabs.empty()) hold_all_ = true;
            for (const TabId id : h.tabs) hold_.insert(id);
            for (auto& [id, p] : ptys_)
                if (held(id)) set_paused(id, true);
            return;
        }
        if (h.tabs.empty()) hold_all_ = false, hold_.clear();
        for (const TabId id : h.tabs) hold_.erase(id);
        maybe_resume({});
    }

    [[nodiscard]] bool held(TabId id) const { return hold_all_ || hold_.contains(id); }

    /// Hand everything over to `h.exe`.
    ///
    /// Where a process can become another binary (POSIX exec): the process
    /// stays, so the shells stay its children; their terminals, the listening
    /// socket and its lock cross exec, and the windows go as a hand-off file
    /// in memory. Programs keep running through the upgrade.
    ///
    /// Where it can't (Windows): the windows are written down, the new
    /// server is started on them, and this one ends. Each tab comes back in
    /// its folder, under its last screen, with a new shell -- what a reboot
    /// brings back, minus the reboot.
    ///
    /// Either way clients' connections close: they reconnect to the zero
    /// that comes up.
    ///
    /// It didn't happen: HandoffFailed, as the answer (folded after this, not
    /// an event handed in from inside the fold) -- everyone carries on here.
    std::optional<Server::Msg> handle(Handoff h) {
        trace_step("hand-off: built (old server)");
        if (!sys::can_hand_over()) return restart_as(std::move(h));
        if (!starts(h.exe)) {
            std::fprintf(stderr, "zero: not handing over to %s: it doesn't start\n", h.exe.c_str());
            return Server::Msg{HandoffFailed{}};
        }
        // Every client gets what it's owed first (its last output, Restarting):
        // briefly blocking, at the very end of this process's life -- 2 s for
        // all of them together, so one that has stopped reading can't hold the
        // upgrade up. What went is counted: if the exec then fails, the rest
        // follows as ever, nothing twice.
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        for (auto& [_, c] : conns_)
            while (c.pending() > 0) {
                auto n = c.s.write_some(c.out.data() + c.out_off, c.pending());
                if (n && *n > 0) { c.out_off += *n; continue; }
                if (!would_block(n) || std::chrono::steady_clock::now() >= until) break;  // gone, or out of time
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        for (auto& w : h.state.windows)
            for (auto& t : w.tabs)
                if (const auto it = ptys_.find(TabId{t.id}); it != ptys_.end() && it->second.term) {
                    t.fd = sys::handle_number(it->second.term->output());
                    t.pending = it->second.out.substr(it->second.out_off);  // keys the shell hasn't taken yet: the next zero gives them
                }
        h.state.listen_fd = sys::handle_number(listen_.handle());
        h.state.lock_fd = sys::server_lock_fd();
        trace_step("hand-off: encoding");
        auto mem = mp::anonymous_file(handoff::encode(h.state));
        trace_step("hand-off: encoded, exec");
        if (!mem) {
            std::fprintf(stderr, "zero: couldn't hand over: %s\n", sys::describe("hand-off file", mem.error()).c_str());
            return Server::Msg{HandoffFailed{}};
        }
        std::vector<mp::native_handle> keep{mem->get()};
        if (h.state.listen_fd >= 0) keep.push_back(sys::native_of(h.state.listen_fd));
        if (h.state.lock_fd >= 0) keep.push_back(sys::native_of(h.state.lock_fd));
        for (const auto& w : h.state.windows)
            for (const auto& t : w.tabs)
                if (t.fd >= 0) keep.push_back(sys::native_of(t.fd));
        std::fflush(stderr);
        auto r = mp::exec_keeping({h.exe, "server", "--handoff", std::to_string(sys::handle_number(mem->borrow()))}, keep);
        // still here: the binary didn't run -- carry on as we were
        std::fprintf(stderr, "zero: couldn't hand over to %s: %s\n", h.exe.c_str(), sys::describe("exec", r.error()).c_str());
        return Server::Msg{HandoffFailed{}};
    }

    /// No exec (Windows): write the windows down, start `h.exe` on them, and
    /// end. The new server waits for this one's lock to go. (Not written, or
    /// not started: HandoffFailed, and this one goes on.)
    std::optional<Server::Msg> restart_as(Handoff h) {
        for (auto& w : h.state.windows)
            for (auto& t : w.tabs) t.fd = -1;   // a new shell each, in its folder, under its screen
        h.state.listen_fd = h.state.lock_fd = -1;
        if (!sys::write_private(handoff_path(), handoff::encode(h.state))) {
            std::fprintf(stderr, "zero: couldn't write the hand-off\n");
            return Server::Msg{HandoffFailed{}};
        }
        auto pid = mp::spawn_detached({h.exe, "server", "--handoff", "0"}, sys::log_path());
        if (!pid) {
            std::fprintf(stderr, "zero: couldn't start %s: %s\n", h.exe.c_str(), sys::describe("spawn", pid.error()).c_str());
            sys::remove_file(handoff_path());
            return Server::Msg{HandoffFailed{}};
        }
        std::fprintf(stderr, "zero: handed over to %s (pid %llu)\n", h.exe.c_str(), static_cast<unsigned long long>(*pid));
        handed_off_ = true;
        if (cx_) cx_->stop(0);
        return std::nullopt;
    }

    void handle(Hangup h) {
        auto it = ptys_.find(h.id);
        if (it == ptys_.end()) return;
        if (it->second.term) it->second.term->hangup();
        ptys_.erase(it);  // (its registrations go first: see Pty)
    }

    void release() {
        conns_.clear();
        for (auto& [_, p] : ptys_)
            if (p.term) p.term->hangup();
        ptys_.clear();
        listen_reg_.reset();
        listen_.close();
        // (Handed off: the socket's path is the next server's now.)
        if (!handed_off_)
            if (auto path = sys::socket_path()) mp::remove_socket_path(*path);
    }

private:
    struct Conn {
        sys::Stream s;
        std::optional<Registration> reg;
        std::string hs;       // the client's handshake bytes, until complete
        bool hs_ok = false;
        wire::FrameReader<proto::ClientMsg> frames;
        std::string out;
        std::size_t out_off = 0;
        bool watching_write = false;
        bool closing = false;
        TabId tab{};
        std::set<TabId> slows;  // ptys paused because this client lags
        bool late = false, stuck = false;  // what the program was last told of it (ClientLag)
        std::chrono::steady_clock::time_point backlog_at{};  // since when it has been owed more than kBehindAt ({}: it isn't)
        std::size_t taken = 0, taken_then = 0;               // bytes its socket took, ever; ...by then
        [[nodiscard]] std::size_t pending() const noexcept { return out.size() - out_off; }
    };

    struct Pty {
        // Declared first, destroyed last: the registrations below are
        // dropped before the terminal they watch (a reactor may be parked in
        // a read on its output).
        std::optional<sys::Pty> term;
        std::uint64_t fg = 0;
        int cwd_age = 0;
        std::int64_t fg_at = 0;  // when a read burst last sampled the foreground job
        std::string fg_name, fg_cwd;
        std::optional<Registration> reg;     // output (+ input, where they're one handle)
        std::optional<Registration> in_reg;  // input, while a write waits (where it's its own handle)
        bool paused = false;
        bool watching_write = false;
        std::string out;            // keys for the shell, from out_off on (written from the front: never moved per write)
        std::size_t out_off = 0;
        TabId id{};
        [[nodiscard]] bool idle() const noexcept { return out_off >= out.size(); }
        [[nodiscard]] bool one_handle() const noexcept { return term && term->input() == term->output(); }
    };

    void accept_all(Cx& cx) {
        for (;;) {
            auto got = listen_.accept();
            if (!got) {
                // Out of handles (or the like): the connection stays queued and the
                // listener stays readable, so the loop would spin on it. Stop
                // watching until something closes (listen_again).
                listen_reg_.reset();
                return;
            }
            if (!*got) return;  // none waiting: the next wake tries again
            sys::Stream s = std::move(**got);
            sys::bigger_buffers(s);
            const ClientId id{next_client_++};
            auto reg = cx.watch(s.handle().get(), mp::interest::read, kClientBit | id.v);
            if (!reg) continue;
            Conn& c = conns_[id];
            c.s = std::move(s);
            c.reg.emplace(std::move(*reg));
            c.out = handshake_bytes();
            flush(c);
            cx.emit(Accepted{id, now_ms()});
        }
    }

    void client_ready(Cx& cx, ClientId id, const readiness& r) {
        auto it = conns_.find(id);
        if (it == conns_.end()) return;
        if (r.writable) {
            flush(it->second);
            if (it->second.closing && it->second.pending() == 0) return gone(cx, id);
        }
        if (r.readable && !read_client(cx, id)) return;
        if ((r.hangup || r.error) && conns_.contains(id)) gone(cx, id);
    }

    /// false when the connection is gone
    bool read_client(Cx& cx, ClientId id) {
        char* const buf = buf_.get();
        for (;;) {
            auto it = conns_.find(id);
            if (it == conns_.end()) return false;
            Conn& c = it->second;
            auto got = c.s.read_some(buf, kClientRead);
            if (would_block(got)) return true;
            if (!got || *got == 0) { gone(cx, id); return false; }
            const std::size_t n = *got;
            std::string_view data{buf, n};
            if (!c.hs_ok) {
                // the greeting, or (frozen, any version) a hand-off request:
                // the magic, a length, a path
                c.hs.append(data);
                data = {};
                // (nothing grows here unread: a greeting is checked at 16 bytes
                // -- whatever came with it in the same read is its frames, of any
                // size -- and a request's path is bounded below)
                if (c.hs.size() < 16) continue;
                if (c.hs.starts_with(std::string_view(proto::kHandoffMagic, 8))) {
                    std::uint64_t len = 0;
                    std::memcpy(&len, c.hs.data() + 8, 8);
                    len = wire::to_le(len);
                    if (len == 0 || len > proto::kHandoffPathMax) { gone(cx, id); return false; }
                    if (c.hs.size() < 16 + len) continue;
                    std::string exe = c.hs.substr(16, len);
                    gone(cx, id);
                    // Only a program this user could run anyway: the real file of one, not
                    // a name that isn't, a folder, or something that isn't ours to start.
                    if (!runnable(exe)) {
                        std::fprintf(stderr, "zero: refusing to hand over to %s: not an executable file\n", exe.c_str());
                        return false;
                    }
                    cx.emit(HandoffAsked{std::move(exe)});
                    return false;
                }
                if (c.hs.substr(0, 16) != handshake_bytes()) { gone(cx, id); return false; }  // other version: refuse
                data = std::string_view(c.hs).substr(16);
                c.hs_ok = true;
            }
            c.frames.feed(data);
            for (;;) {
                auto msg = c.frames.next();
                if (!msg) {
                    std::fprintf(stderr, "zero: client %u sent a bad frame (%.*s); dropping it\n", id.v,
                                 static_cast<int>(wire::describe(msg.error()).size()), wire::describe(msg.error()).data());
                    gone(cx, id);
                    return false;
                }
                if (!*msg) break;
                cx.emit(FromClient{id, std::move(**msg), now_ms()});
                if (!conns_.contains(id)) return false;  // the program dropped it
            }
            // drained (a short read): the loop is level-triggered and wakes again
            // if more comes -- no read just to hear would-block
            if (n < kClientRead) return true;
        }
    }

    void gone(Cx& cx, ClientId id) {
        auto it = conns_.find(id);
        if (it == conns_.end()) return;
        const TabId sid = it->second.tab;
        conns_.erase(it);
        cx.emit(ClientGone{id});
        maybe_resume(sid);
        listen_again(cx);
    }

    /// A handle came free: listen again, if accepting had to stop for want of one.
    void listen_again(Cx& cx) {
        if (listen_reg_ || !listen_.handle().get() || handed_off_) return;
        if (auto reg = cx.watch(listen_.handle().get(), mp::interest::read, kListen)) listen_reg_.emplace(std::move(*reg));
    }

    /// Is client `id` stuck: owed a lot for a while, and hardly taking any?
    /// Said once. (Asked when more comes for it, and on every FgTick: the
    /// shell it holds up is paused, and brings nothing more.)
    std::optional<ClientLag> stuck(ClientId id, Conn& c) {
        if (c.stuck || c.pending() <= kBehindAt) return std::nullopt;
        const auto now = std::chrono::steady_clock::now();
        if (c.backlog_at == std::chrono::steady_clock::time_point{}) {
            c.backlog_at = now;
            c.taken_then = c.taken;
            return std::nullopt;
        }
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - c.backlog_at).count();
        if (ms < 500) return std::nullopt;
        if ((c.taken - c.taken_then) / static_cast<std::size_t>(ms) >= 1000) {  // (1 MB/s: busy, not stuck; look again from here)
            c.backlog_at = now;
            c.taken_then = c.taken;
            return std::nullopt;
        }
        c.late = c.stuck = true;
        return ClientLag{id, true, true};
    }

    void flush(Conn& c) {
        sys::lat("s.flush");
        while (c.pending() > 0) {
            auto n = c.s.write_some(c.out.data() + c.out_off, c.pending());
            if (n && *n > 0) { c.out_off += *n; c.taken += *n; continue; }
            break;  // would block, or a dead peer (its read side reports the hangup)
        }
        if (c.out_off == c.out.size()) {
            c.out.clear();
            c.out_off = 0;
        } else if (c.out_off > (1u << 20)) {
            c.out.erase(0, c.out_off);
            c.out_off = 0;
        }
        if (c.pending() <= kBehindAt) c.backlog_at = {};
        const bool want = c.pending() > 0;
        if (want != c.watching_write && c.reg &&
            c.reg->modify(want ? mp::interest::read_write : mp::interest::read))
            c.watching_write = want;
        if (!want) maybe_resume(c.tab);
    }

    // ── ptys ────────────────────────────────────────────────────────────

    void watch_pty(TabId id, Pty& p) {
        if (!cx_ || p.paused || !p.term) return;
        const bool one = p.one_handle();
        const auto what = one && !p.idle() ? mp::interest::read_write : mp::interest::read;
        p.reg.reset();
        auto reg = cx_->watch(p.term->output().get(), what, kPtyBit | id.v);
        if (reg) p.reg.emplace(std::move(*reg));
        p.watching_write = one && !p.idle();
        p.id = id;
        if (!one && !p.idle()) watch_input(p, true);
    }

    /// Where input is a handle of its own: watched for write only while a
    /// write is waiting (an idle pipe's free space is not news).
    void watch_input(Pty& p, bool want) {
        if (!cx_ || !p.term || p.one_handle()) return;
        if (!want) { p.in_reg.reset(); return; }
        if (p.in_reg) return;
        auto reg = cx_->watch(p.term->input().get(), mp::interest::write, kPtyInBit | p.id.v);
        if (reg) p.in_reg.emplace(std::move(*reg));
    }

    void set_paused(TabId id, bool paused) {
        auto it = ptys_.find(id);
        if (it == ptys_.end() || it->second.paused == paused) return;
        Pty& p = it->second;
        p.paused = paused;
        if (paused) {
            p.reg.reset();
        } else {
            watch_pty(id, p);
        }
    }

    void maybe_resume(TabId) {
        // every paused pty whose lagging clients have all caught up (or left),
        // and that a restart isn't holding
        for (auto& [id, p] : ptys_) {
            if (!p.paused || held(id)) continue;
            bool lags = false;
            for (const auto& [_, c] : conns_) lags = lags || (c.slows.contains(id) && c.pending() > kResumeAt);
            if (!lags) {
                for (auto& [_, c] : conns_) c.slows.erase(id);
                set_paused(id, false);
            }
        }
    }

    void pty_ready(Cx& cx, TabId id, const readiness& r) {
        auto it = ptys_.find(id);
        if (it == ptys_.end() || !it->second.term) return;
        if (r.writable) flush_pty(it->second);
        if (!r.readable && !r.hangup && !r.error) return;

        sys::lat("s.pty");
        // Up to 16 KiB per wake, into buf_ (allocated once), then on: the
        // loop is level-triggered, so a flood just wakes again. Small
        // batches PIPELINE -- the client draws one while this parses the
        // next -- where draining 1 MiB at once left each side idle half the
        // time: a 64 MB cat took 600 ms at 1 MiB, 430-470 at 16 KiB, and
        // 530+ at 32 KiB (measured). And a keystroke's echo never pays for a
        // fresh 64 KiB string (that was ~6 us of it).
        // (no stopping at a short read: a pty hands over 4 KB or less per
        // read, and draining to the cap is what batches a flood at all)
        bool closed = false;
        auto& term = *it->second.term;
        std::size_t got = 0;
        while (got < kPtyBatch) {
            auto n = term.read_some(buf_.get() + got, kPtyBatch - got);
            if (n && *n > 0) { got += *n; continue; }
            if (!would_block(n)) closed = true;  // the end of its output: the tab is over
            break;
        }
        std::string data(buf_.get(), got);
        // The foreground job (and where it is) changes when a command starts
        // or ends: sampled as the tab prints, no shell integration needed --
        // at most every kFgSampleMs. Asking isn't free everywhere: Windows has
        // no foreground group, so it's a snapshot of every process on the
        // machine; a tab animating at 60 fps made that hundreds a second.
        if (const std::int64_t t = now_ms(); t - it->second.fg_at >= kFgSampleMs) {
            it->second.fg_at = t;
            sample(cx, id, it->second, false);
        }
        if (!data.empty()) {
            cx.emit(PtyData{id, std::move(data), now_ms()});
        }
        if (closed && ptys_.contains(id)) {
            ptys_.erase(id);
            cx.emit(PtyClosed{id});
        }
    }

    void flush_pty(Pty& p) {
        if (!p.term) return;
        while (!p.idle()) {
            auto n = p.term->write_some(p.out.data() + p.out_off, p.out.size() - p.out_off);
            if (n && *n > 0) { p.out_off += *n; continue; }
            if (!n && !would_block(n)) p.out.clear(), p.out_off = 0;  // the terminal is going: its end is on the read side
            break;
        }
        if (p.idle()) {
            p.out.clear();
            p.out_off = 0;
        } else if (p.out_off > (1u << 20)) {
            p.out.erase(0, p.out_off);
            p.out_off = 0;
        }
        const bool want = !p.idle();
        if (p.one_handle()) {
            if (want != p.watching_write && p.reg &&
                p.reg->modify(want ? mp::interest::read_write : mp::interest::read))
                p.watching_write = want;
        } else {
            watch_input(p, want);
        }
    }

    sys::Listener listen_;
    std::optional<Registration> listen_reg_;
    // Read scratch, allocated once and never zero-filled. As local arrays,
    // C++26 (erroneous behaviour) would memset 64 + 128 KiB on every
    // keystroke's round trip -- the largest cost of its echo.
    static constexpr std::size_t kClientRead = 64 * 1024, kPtyRead = 128 * 1024, kPtyBatch = 16 * 1024;
    std::unique_ptr<char[]> buf_ = std::make_unique_for_overwrite<char[]>(kPtyRead);
    Cx* cx_ = nullptr;
    std::map<ClientId, Conn> conns_;
    std::map<TabId, Pty> ptys_;
    std::uint32_t next_client_ = 1;
    bool handed_off_ = false;
    bool hold_all_ = false;     // a restart holds every shell's output (HoldPtys with no list)
    std::set<TabId> hold_;      // ...or these (their window's terminal is coming back)
};

int run_server(bool foreground, int handoff_fd) {
    term::install_image_decoders();  // (pictures in a split tab's frames: the model decodes what its programs send)
    trace_step("server: started");
    sys::write_shell_hooks();  // (zsh's: the tabs' shells read them; bash's travel in its environment)
    if (!foreground) mp::log_crashes("zero: server");
    auto path = sys::socket_path();
    if (!path) {
        std::fprintf(stderr, "zero: %s\n", path.error().c_str());
        return 1;
    }
    // Handed over (an upgrade). POSIX: the socket, its lock and the shells
    // came with the process; the windows, in the hand-off file. Windows: the
    // windows, in a file the server before wrote (handoff_fd == 0) -- each
    // tab gets a new shell under its screen.
    std::optional<handoff::State> taken;
    if (handoff_fd > 0) {
        auto bytes = mp::read_all(mp::owned_handle{sys::native_of(handoff_fd)});
        if (bytes) taken = handoff::decode(*bytes);
    } else if (handoff_fd == 0) {
        const std::string hp = handoff_path();
        taken = handoff::decode(sys::read_file(hp).value_or(""));
        sys::remove_file(hp);
    }
    if (handoff_fd >= 0 && !taken) {
        // What came with the exec -- the socket, its lock, the shells'
        // terminals -- can't be told apart without it: let go of it all, so
        // this server can listen at all, and the windows come back from the
        // save (new shells, under their output) instead of not at all.
        std::fprintf(stderr, "zero: the hand-off was unreadable; bringing the windows back from the save\n");
        sys::drop_inherited();
    }
    if (taken) trace_step("hand-off: decoded");

    sys::Result<sys::Listener> listener = std::unexpected(std::string("no listener"));
    if (taken && taken->listen_fd >= 0) {
        if (taken->lock_fd >= 0) {
            mp::set_close_on_exec(sys::native_of(taken->lock_fd));
            sys::adopt_server_lock(taken->lock_fd);
        } else {
            if (!sys::take_server_lock(*path)) {  // (it went with the exec: take it again)
                std::fprintf(stderr, "zero: another server holds %s; not taking over\n", path->c_str());
                return 1;
            }
        }
        listener = sys::Listener::adopt(sys::native_of(taken->listen_fd));
    } else {
        // The server before may be on its way out, holding the lock until its
        // last save is down (or, after a Windows hand-off, until it's gone):
        // wait for it, briefly. One that answers is there to stay.
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        for (;;) {
            listener = sys::listen_at(*path);
            if (listener || std::chrono::steady_clock::now() >= until) break;
            if (handoff_fd != 0 && sys::connect_at(*path)) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    if (!listener) {
        std::fprintf(stderr, "zero: %s\n", listener.error().c_str());
        return 1;
    }
    if (!foreground) std::fprintf(stderr, "zero: server %lld listening on %s\n", static_cast<long long>(sys::current_pid()), path->c_str());
    Host host{std::move(*listener)};
    maya::run_options opt;
    opt.kernel.fold_budget_time = std::chrono::milliseconds(100);
    if (std::getenv("ZERO_TRACE_START"))  // (what holds the loop up: every update over 5 ms, in the log)
        opt.kernel.slow = [](std::string_view leaf, std::size_t, std::chrono::nanoseconds took) {
            if (took > std::chrono::milliseconds(5))
                std::fprintf(stderr, "zero: slow update: %.*s took %.1f ms\n", static_cast<int>(leaf.size()), leaf.data(),
                             std::chrono::duration<double, std::milli>(took).count());
        };
    const auto t_load = std::chrono::steady_clock::now();
    // Bring back the windows of the last run (reboot, crash, kill -9) --
    // or, handed over, the ones that came with the hand-off (the file isn't
    // needed then: it's only read when it's what we restore from).
    std::string saved;
    if (const std::string sp = state_path(); !sp.empty() && !taken) saved = sys::read_file(sp).value_or("");
    bool unread = false;
    auto [model, start] = taken ? Server::adopt(std::move(*taken), now_ms()) : Server::restore(saved, now_ms(), &unread);
    if (unread) {
        // Damaged, or another zero's (an older one run after a newer): the
        // first save of this run would write over the only copy of those
        // windows. Kept beside it, and said.
        const std::string sp = state_path(), aside = sp + ".unread";
        const bool kept = sys::rename_file(sp, aside);
        std::fprintf(stderr, "zero: the saved windows in %s couldn't be read (damaged, or another zero's)%s%s\n", sp.c_str(),
                     kept ? "; kept as " : "", kept ? aside.c_str() : "");
    }
    if (std::getenv("ZERO_TRACE_START"))
        std::fprintf(stderr, "zero: %s %zu window(s) in %.1f ms (%zu bytes)\n", taken ? "took over" : "restored", model.windows.size(),
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_load).count(), saved.size());
    model.session_path = sys::session_path();
    model.state_path = state_path();  // (saving is the model's, in the background)
    const auto ended = [](int rc) {
        std::fprintf(stderr, "zero: server %lld ended (%d)\n", static_cast<long long>(sys::current_pid()), rc);
        return rc;
    };
    if (!model.windows.empty())
        std::fprintf(stderr, taken ? "zero: took over %zu window(s)\n" : "zero: brought back %zu window(s)\n", model.windows.size());
    maya::durable<Server> d;
    d.resume = std::move(model);
    d.resume_cmd = std::move(start);
    trace_step("server: serving");
    return ended(maya::run_on<Server>(host, std::move(opt), std::move(d)));
}

}  // namespace zero::server
