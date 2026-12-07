// The server's host: every fd lives here. Listening socket, client sockets
// (handshake, framing, buffered writes with backpressure) and pty masters.

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <sys/stat.h>
#include <sys/socket.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#if __has_include(<execinfo.h>)
#include <execinfo.h>
#define ZERO_HAVE_BACKTRACE 1
#endif

#include "zero/server/server.hpp"

namespace zero::server {

namespace {

/// An anonymous file the hand-off is written to and the next zero reads:
/// memfd on Linux; elsewhere a temp file, unlinked at once.
int handoff_file() {
#if defined(__linux__)
    return ::memfd_create("zero-handoff", 0);
#else
    std::string t = (std::getenv("TMPDIR") && *std::getenv("TMPDIR") ? std::string(std::getenv("TMPDIR")) : std::string("/tmp")) + "/zero-handoff-XXXXXX";
    const int fd = ::mkstemp(t.data());
    if (fd >= 0) ::unlink(t.c_str());
    return fd;
#endif
}


using maya::readiness;
using Registration = maya::platform::native_reactor::registration;

constexpr std::uint64_t kListen = 1;
constexpr std::uint64_t kClientBit = 1ull << 32;
constexpr std::uint64_t kPtyBit = 2ull << 32;
constexpr std::size_t kPauseAt = 1u << 20;    // pause a pty when a client lags by 1 MiB
constexpr std::size_t kResumeAt = 256u << 10;  // ...and resume once it's under 256 KiB

std::int64_t now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

/// Where the server keeps its windows between runs: $XDG_STATE_HOME/zero/
/// state (~/.local/state/zero/state), or next to $ZERO_SOCKET when set (so
/// tests and second servers keep their own). Empty: don't persist.
std::string state_path() {
    if (const char* e = std::getenv("ZERO_STATE"); e) return e;  // "" turns it off
    if (const char* s = std::getenv("ZERO_SOCKET"); s && *s) return std::string(s) + ".state";
    std::string dir;
    if (const char* x = std::getenv("XDG_STATE_HOME"); x && *x) dir = x;
    else if (const char* h = std::getenv("HOME"); h && *h) dir = std::string(h) + "/.local/state";
    else return {};
    return dir + "/zero/state";
}

void write_state(const std::string& path, const std::string& bytes) {
    if (path.empty()) return;
    for (std::size_t i = 1; i < path.size(); ++i)
        if (path[i] == '/') ::mkdir(path.substr(0, i).c_str(), 0700);
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return;
        f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!f) return;
    }
    ::chmod(tmp.c_str(), 0600);       // what your shells printed is yours alone
    std::rename(tmp.c_str(), path.c_str());  // atomic: never half a file
}

std::string handshake_bytes() { return proto::greeting(); }

}  // namespace

class Host {
public:
    using event_type = std::variant<Accepted, FromClient, ClientGone, PtyData, PtyClosed, Foreground, HandoffAsked>;
    using Cx = maya::host_context<Host>;

    explicit Host(Fd listen) : listen_{std::move(listen)} {}

    void attach(Cx& cx) {
        cx_ = &cx;
        auto reg = cx.watch(listen_.get(), maya::platform::interest::read, kListen);
        if (!reg) { cx.stop(70); return; }
        listen_reg_.emplace(std::move(*reg));
        // shells started before the loop ran (windows brought back at start)
        for (auto& [id, p] : ptys_)
            if (!p.reg) watch_pty(id, p);
    }

    void on_ready(Cx& cx, const readiness& r) {
        if (r.token == kListen) return accept_all(cx);
        const std::uint32_t id = static_cast<std::uint32_t>(r.token);
        if (r.token & kPtyBit) return pty_ready(cx, TabId{id}, r);
        if (r.token & kClientBit) return client_ready(cx, ClientId{id}, r);
    }

    void on_signal(Cx&, maya::sig s) {
        if (s != maya::sig::child) return;
        int st = 0;
        while (::waitpid(-1, &st, WNOHANG) > 0) {}  // reap; a tab ends when its pty closes
    }

    // ── effects ─────────────────────────────────────────────────────────

    void handle(ToClient t) {
        auto it = conns_.find(t.id);
        if (it == conns_.end()) return;
        Conn& c = it->second;
        c.tab = t.tab;
        c.out.append(t.frames);
        flush(c);
        // A lagging client slows whatever is producing right now (a pane of
        // a split tab has its own pty): that pty pauses until it catches up.
        if (c.pending() > kPauseAt) {
            const TabId src = t.from ? t.from : t.tab;
            set_paused(src, true);
            c.slows.insert(src);
        }
    }

    void handle(DropClient d) {
        auto it = conns_.find(d.id);
        if (it == conns_.end()) return;
        it->second.closing = true;
        flush(it->second);
        if (it->second.pending() == 0) conns_.erase(it);
    }

    /// The tab's shell's terminal to a client, with the frame that says so
    /// (SCM_RIGHTS rides with its first byte). Only when nothing is queued
    /// for that shell (the client's earlier keys must reach it first) nor for
    /// that client (the frame must go out in order); else the frame goes alone
    /// -- refused, and the client keeps sending its keys through us.
    void handle(GiveInput g) {
        const auto ct = conns_.find(g.client);
        if (ct == conns_.end()) return;
        Conn& c = ct->second;
        const auto pt = ptys_.find(g.tab);
        if (pt == ptys_.end() || c.pending() > 0 || !pt->second.out.empty() || pt->second.paused) {
            c.out.append(g.frame);  // the answer, without the terminal: refused
            flush(c);
            return;
        }
        int fd = pt->second.master.get();
        iovec iov{g.frame.data(), g.frame.size()};
        alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int))]{};
        msghdr mh{};
        mh.msg_iov = &iov;
        mh.msg_iovlen = 1;
        mh.msg_control = ctl;
        mh.msg_controllen = sizeof ctl;
        cmsghdr* cm = CMSG_FIRSTHDR(&mh);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        cm->cmsg_len = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(cm), &fd, sizeof fd);
        ssize_t n;
        do n = ::sendmsg(c.fd.get(), &mh, sys::kSendFlags);
        while (n < 0 && errno == EINTR);
        if (n <= 0) {  // nothing went: answer without the terminal
            c.out.append(g.frame);
            flush(c);
            return;
        }
        if (static_cast<std::size_t>(n) < g.frame.size()) {  // the rest of the frame, as any bytes
            c.out.append(g.frame, static_cast<std::size_t>(n));
            flush(c);
        }
    }

    void handle(ToPty t) {
        sys::lat("s.topty");
        auto it = ptys_.find(t.id);
        if (it == ptys_.end()) return;
        it->second.out.append(t.bytes);
        flush_pty(it->first, it->second);
    }

    void handle(SizePty s) {
        if (auto it = ptys_.find(s.id); it != ptys_.end()) sys::set_pty_size(it->second.master.get(), s.size);
    }

    Server::Msg handle(Spawn s) {
        auto sp = sys::spawn_pty(s.spec);
        if (!sp) return SpawnFailed{s.id, sp.error()};
        Pty& p = ptys_[s.id];
        p.master = std::move(sp->master);
        p.pid = sp->pid;
        watch_pty(s.id, p);
        return Spawned{s.id, p.pid};
    }

    void handle(Persist p) { write_state(state_path(), p.bytes); }

    // Every so often, every terminal: a command that prints nothing is
    // still what the tab runs. The job is an ioctl; its folder is read only
    // when the job changed (or now and then, a cd).
    void handle(SampleFg) {
        if (!cx_) return;
        for (auto& [id, p] : ptys_) sample(*cx_, id, p, true);
    }

    template <class C, class P>  // (P: Pty, declared below)
    void sample(C& cx, TabId id, P& p, bool slow) {
        const pid_t fg = sys::foreground_pgrp(p.master.get());
        if (fg != p.fg || p.cwd_age++ > (slow ? 4 : 32)) {
            p.fg = fg;
            p.cwd_age = 0;
            std::string cwd = sys::foreground_cwd(p.master.get());
            std::string name = sys::foreground_name(p.master.get());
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
        sys::set_cloexec(a.fd);
        sys::set_nonblocking(a.fd);
        Pty& p = ptys_[a.id];
        p.master = Fd{a.fd};
        p.pid = a.pid;
        watch_pty(a.id, p);
    }

    /// Hand everything over to `h.exe`: the process stays (the shells are its
    /// children), the shells' terminals, the listening socket and its lock
    /// cross exec; the windows go as a hand-off file in memory. Clients'
    /// connections close: they reconnect to the zero that comes up.
    void handle(Handoff h) {
        for (auto& w : h.state.windows)
            for (auto& t : w.tabs)
                if (const auto it = ptys_.find(TabId{t.id}); it != ptys_.end()) t.fd = it->second.master.get();
        h.state.listen_fd = listen_.get();
        h.state.lock_fd = sys::server_lock_fd();
        const std::string bytes = handoff::encode(h.state);
        const int mem = handoff_file();  // (not close-on-exec: it's for the next one)
        const bool ok = mem >= 0 && ::write(mem, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()) && ::lseek(mem, 0, SEEK_SET) == 0;
        if (!ok) {
            std::fprintf(stderr, "zero: couldn't hand over: %s\n", std::strerror(errno));
            if (mem >= 0) ::close(mem);
            return;
        }
        std::vector<int> keep{h.state.listen_fd, h.state.lock_fd};
        for (const auto& [_, p] : ptys_) keep.push_back(p.master.get());
        for (const int fd : keep)
            if (fd >= 0) ::fcntl(fd, F_SETFD, 0);
        const std::string mem_s = std::to_string(mem);
        std::fflush(stderr);
        ::execl(h.exe.c_str(), h.exe.c_str(), "server", "--handoff", mem_s.c_str(), static_cast<char*>(nullptr));
        // still here: the binary didn't run -- carry on as we were
        std::fprintf(stderr, "zero: couldn't hand over to %s: %s\n", h.exe.c_str(), std::strerror(errno));
        for (const int fd : keep)
            if (fd >= 0) sys::set_cloexec(fd);
        ::close(mem);
    }

    void handle(Hangup h) {
        auto it = ptys_.find(h.id);
        if (it == ptys_.end()) return;
        const pid_t pid = it->second.pid;
        ptys_.erase(it);  // closing the master hangs up the terminal
        if (pid > 0) ::kill(-pid, SIGHUP);
    }

    void release() {
        conns_.clear();
        for (auto& [_, p] : ptys_)
            if (p.pid > 0) ::kill(-p.pid, SIGHUP);
        ptys_.clear();
        listen_reg_.reset();
        listen_.reset();
        if (auto path = sys::socket_path()) ::unlink(path->c_str());
    }

private:
    struct Conn {
        Fd fd;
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
        [[nodiscard]] std::size_t pending() const noexcept { return out.size() - out_off; }
    };

    struct Pty {
        Fd master;
        pid_t pid = -1;
        pid_t fg = -1;
        int cwd_age = 0;
        std::string fg_name, fg_cwd;
        std::optional<Registration> reg;
        bool paused = false;
        bool watching_write = false;
        std::string out;
    };

    void accept_all(Cx& cx) {
        for (;;) {
            const int fd = sys::accept_unix(listen_.get());
            if (fd >= 0) sys::bigger_buffers(fd);
            if (fd < 0) {
                if (errno == EINTR) continue;
                return;  // EAGAIN, or out of fds: try again on the next wake
            }
            const ClientId id{next_client_++};
            Conn& c = conns_[id];
            c.fd.reset(fd);
            auto reg = cx.watch(fd, maya::platform::interest::read, kClientBit | id.v);
            if (!reg) { conns_.erase(id); continue; }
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
            const ssize_t n = ::read(c.fd.get(), buf, kClientRead);
            if (n == 0) { gone(cx, id); return false; }
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) return true;
                gone(cx, id);
                return false;
            }
            std::string_view data{buf, static_cast<std::size_t>(n)};
            if (!c.hs_ok) {
                // the greeting, or (frozen, any version) a hand-off request:
                // the magic, a length, a path
                c.hs.append(data);
                data = {};
                if (c.hs.size() < 16) continue;
                if (c.hs.starts_with(std::string_view(proto::kHandoffMagic, 8))) {
                    std::uint64_t len = 0;
                    std::memcpy(&len, c.hs.data() + 8, 8);
                    len = wire::to_le(len);
                    if (len == 0 || len > proto::kHandoffPathMax) { gone(cx, id); return false; }
                    if (c.hs.size() < 16 + len) continue;
                    std::string exe = c.hs.substr(16, len);
                    gone(cx, id);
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
            // if more comes -- no read just to hear EAGAIN
            if (static_cast<std::size_t>(n) < kClientRead) return true;
        }
    }

    void gone(Cx& cx, ClientId id) {
        auto it = conns_.find(id);
        if (it == conns_.end()) return;
        const TabId sid = it->second.tab;
        conns_.erase(it);
        cx.emit(ClientGone{id});
        maybe_resume(sid);
    }

    void flush(Conn& c) {
        sys::lat("s.flush");
        while (c.pending() > 0) {
            const ssize_t n = ::send(c.fd.get(), c.out.data() + c.out_off, c.pending(), sys::kSendFlags);
            if (n > 0) { c.out_off += static_cast<std::size_t>(n); continue; }
            if (n < 0 && errno == EINTR) continue;
            break;  // EAGAIN, or a dead peer (its read side reports the hangup)
        }
        if (c.out_off == c.out.size()) {
            c.out.clear();
            c.out_off = 0;
        } else if (c.out_off > (1u << 20)) {
            c.out.erase(0, c.out_off);
            c.out_off = 0;
        }
        const bool want = c.pending() > 0;
        if (want != c.watching_write && c.reg &&
            c.reg->modify(want ? maya::platform::interest::read_write : maya::platform::interest::read))
            c.watching_write = want;
        if (!want) maybe_resume(c.tab);
    }

    // ── ptys ────────────────────────────────────────────────────────────

    void watch_pty(TabId id, Pty& p) {
        if (!cx_ || p.paused) return;
        const auto what = p.out.empty() ? maya::platform::interest::read : maya::platform::interest::read_write;
        auto reg = cx_->watch(p.master.get(), what, kPtyBit | id.v);
        if (reg) p.reg.emplace(std::move(*reg));
        p.watching_write = !p.out.empty();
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
        // every paused pty whose lagging clients have all caught up (or left)
        for (auto& [id, p] : ptys_) {
            if (!p.paused) continue;
            bool held = false;
            for (const auto& [_, c] : conns_) held = held || (c.slows.contains(id) && c.pending() > kResumeAt);
            if (!held) {
                for (auto& [_, c] : conns_) c.slows.erase(id);
                set_paused(id, false);
            }
        }
    }

    void pty_ready(Cx& cx, TabId id, const readiness& r) {
        auto it = ptys_.find(id);
        if (it == ptys_.end()) return;
        if (r.writable) flush_pty(id, it->second);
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
        const int fd = it->second.master.get();
        std::size_t got = 0;
        while (got < kPtyBatch) {
            const ssize_t n = ::read(fd, buf_.get() + got, kPtyBatch - got);
            if (n > 0) { got += static_cast<std::size_t>(n); continue; }
            if (n < 0 && errno == EINTR) continue;
            if (!(n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))) closed = true;  // EIO: the tab is over
            break;
        }
        std::string data(buf_.get(), got);
        // The foreground job (and where it is) changes when a command starts
        // or ends: cheap to sample per read burst, no shell integration needed.
        sample(cx, id, it->second, false);
        if (!data.empty()) {
            cx.emit(PtyData{id, std::move(data), now_ms()});
        }
        if (closed && ptys_.contains(id)) {
            ptys_.erase(id);
            cx.emit(PtyClosed{id});
        }
    }

    void flush_pty(TabId id, Pty& p) {
        while (!p.out.empty()) {
            const ssize_t n = ::write(p.master.get(), p.out.data(), p.out.size());
            if (n > 0) { p.out.erase(0, static_cast<std::size_t>(n)); continue; }
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        const bool want = !p.out.empty();
        if (want != p.watching_write && p.reg &&
            p.reg->modify(want ? maya::platform::interest::read_write : maya::platform::interest::read))
            p.watching_write = want;
        (void)id;
    }

    Fd listen_;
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
};

namespace {
// The server is a daemon: its stderr is the log, and nobody watches it die.
// A fatal signal leaves a line and a backtrace there (async-signal-safe:
// write(2), backtrace_symbols_fd), then takes the process as it would have.
constexpr int kFatal[] = {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT};

void crashed(int sig) {
    char msg[64] = "zero: server crashed (signal ";
    std::size_t n = std::strlen(msg);
    if (sig >= 10) msg[n++] = static_cast<char>('0' + sig / 10);
    msg[n++] = static_cast<char>('0' + sig % 10);
    msg[n++] = ')';
    msg[n++] = '\n';
    (void)!::write(2, msg, n);
#ifdef ZERO_HAVE_BACKTRACE
    void* frames[48];
    ::backtrace_symbols_fd(frames, ::backtrace(frames, 48), 2);
#endif
    std::signal(sig, SIG_DFL);
    ::raise(sig);
}
}  // namespace

int run_server(bool foreground, int handoff_fd) {
    std::signal(SIGPIPE, SIG_IGN);
    if (!foreground) {
#ifdef ZERO_HAVE_BACKTRACE
        { void* warm[1]; (void)::backtrace(warm, 1); }  // (loads libgcc now: not in the handler)
#endif
        for (const int s : kFatal) std::signal(s, crashed);
    }
    auto path = sys::socket_path();
    if (!path) {
        std::fprintf(stderr, "zero: %s\n", path.error().c_str());
        return 1;
    }
    // Handed over (an upgrade): the socket, its lock and the shells come with
    // the process; the windows, in the hand-off file.
    std::optional<handoff::State> taken;
    if (handoff_fd >= 0) {
        std::string bytes;
        char b[65536];
        for (ssize_t n; (n = ::read(handoff_fd, b, sizeof b)) > 0;) bytes.append(b, static_cast<std::size_t>(n));
        ::close(handoff_fd);
        taken = handoff::decode(bytes);
        if (!taken) {
            std::fprintf(stderr, "zero: the hand-off was unreadable; starting fresh\n");
        } else {
            sys::set_cloexec(taken->listen_fd);
            sys::set_cloexec(taken->lock_fd);
            sys::adopt_server_lock(taken->lock_fd);
        }
    }
    auto fd = taken ? sys::Result<Fd>{Fd{taken->listen_fd}} : sys::listen_unix(*path);
    if (!fd) {
        std::fprintf(stderr, "zero: %s\n", fd.error().c_str());
        return 1;
    }
    if (!foreground) std::fprintf(stderr, "zero: server %d listening on %s\n", ::getpid(), path->c_str());
    // The client that started us waits on this: listening is ready (a
    // connection now is queued and taken as soon as the loop runs).
    if (const char* r = std::getenv("ZERO_READY_FD"); r && *r) {
        const int rfd = std::atoi(r);
        ::unsetenv("ZERO_READY_FD");  // (never a shell's)
        if (rfd > 2) {
            const char one = 1;
            (void)!::write(rfd, &one, 1);
            ::close(rfd);
        }
    }
    Host host{std::move(*fd)};
    maya::run_options opt;
    opt.kernel.fold_budget_time = std::chrono::milliseconds(100);
    // Bring back the windows of the last run (reboot, crash, kill -9).
    std::string saved;
    if (const std::string sp = state_path(); !sp.empty()) {
        std::ifstream f(sp, std::ios::binary);
        std::ostringstream ss;
        ss << f.rdbuf();
        saved = ss.str();
    }
    auto [model, start] = taken ? Server::adopt(*taken, now_ms()) : Server::restore(saved, now_ms());
    const auto ended = [](int rc) {
        std::fprintf(stderr, "zero: server %d ended (%d)\n", static_cast<int>(::getpid()), rc);
        return rc;
    };
    if (model.windows.empty()) return ended(maya::run_on<Server>(host, std::move(opt)));
    std::fprintf(stderr, taken ? "zero: took over %zu window(s)\n" : "zero: brought back %zu window(s)\n", model.windows.size());
    maya::durable<Server> d;
    d.resume = std::move(model);
    d.resume_cmd = std::move(start);
    return ended(maya::run_on<Server>(host, std::move(opt), std::move(d)));
}

}  // namespace zero::server
