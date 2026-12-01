// The client's host: the terminal (raw stdin, stdout) and the server socket.

#include <cerrno>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/socket.h>
#include <unistd.h>

#include "zero/client/client.hpp"
#include "zero/sys/sys.hpp"
#include "zero/term/snapshot.hpp"

namespace zero::client {

namespace {

using Registration = jaal::platform::native_reactor::registration;
constexpr std::uint64_t kStdin = 1;
constexpr std::uint64_t kSock = 2;

std::int64_t now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string handshake_bytes() {
    std::string h(proto::kMagic, sizeof proto::kMagic);
    const auto fp = wire::to_le(proto::kFingerprint);
    h.append(reinterpret_cast<const char*>(&fp), sizeof fp);
    return h;
}

void send_frame(int fd, const proto::ClientMsg& m) {
    std::string f;
    wire::append_frame(f, m);
    sys::write_all(fd, f.data(), f.size());
}

/// Blocking: read and verify the server's 16-byte greeting.
std::expected<void, std::string> expect_handshake(int fd) {
    std::string got;
    char buf[16];
    while (got.size() < 16) {
        const ssize_t n = ::read(fd, buf, 16 - got.size());
        if (n <= 0) return std::unexpected(std::string("server closed the connection"));
        got.append(buf, static_cast<std::size_t>(n));
    }
    if (got.compare(0, 8, std::string(proto::kMagic, 8)) != 0) return std::unexpected(std::string("not a zero server"));
    if (got != handshake_bytes())
        return std::unexpected(std::string("the running server is a different version of zero; "
                                           "run `zero kill-server` (sessions will end) or finish them first"));
    return {};
}

}  // namespace

class Host {
public:
    using event_type = std::variant<Stdin, FromServer, Winch, ServerLost>;
    using Cx = jaal::host_context<Host>;

    Host(Fd sock, sys::RawMode& raw) : sock_{std::move(sock)}, raw_{raw} {}

    void attach(Cx& cx) {
        sys::set_nonblocking(sock_.get());
        auto a = cx.watch(0, jaal::interest::read, kStdin);
        auto b = cx.watch(sock_.get(), jaal::interest::read, kSock);
        if (!a || !b) { cx.stop(70); return; }
        stdin_reg_.emplace(std::move(*a));
        sock_reg_.emplace(std::move(*b));
    }

    void on_ready(Cx& cx, const jaal::readiness& r) {
        char buf[64 * 1024];
        if (r.token == kStdin) {
            const ssize_t n = ::read(0, buf, sizeof buf);
            if (n > 0) cx.emit(Stdin{std::string(buf, static_cast<std::size_t>(n)), now_ms()});
            else if (n == 0 || (errno != EINTR && errno != EAGAIN)) cx.stop(0);  // terminal gone
            return;
        }
        if (r.token != kSock) return;
        for (;;) {
            const ssize_t n = ::read(sock_.get(), buf, sizeof buf);
            if (n == 0) { cx.emit(ServerLost{"connection closed"}); return; }
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) return;
                cx.emit(ServerLost{std::strerror(errno)});
                return;
            }
            frames_.feed(std::string_view(buf, static_cast<std::size_t>(n)));
            for (;;) {
                auto msg = frames_.next();
                if (!msg) { cx.emit(ServerLost{"corrupt data from server"}); return; }
                if (!*msg) break;
                cx.emit(FromServer{std::move(**msg), now_ms()});
                if (done_) return;
            }
        }
    }

    void on_signal(Cx& cx, jaal::sig s) {
        if (s == jaal::sig::resize) cx.emit(Winch{sys::tty_size(1)});
    }

    void handle(WriteTty w) { sys::write_all(1, w.bytes.data(), w.bytes.size()); }
    void handle(Send s) { send_frame(sock_.get(), s.msg); }
    void handle(Farewell f) {
        farewell_ = std::move(f.text);
        done_ = true;
    }

    void release() {
        const std::string_view reset = term::reset_modes();
        sys::write_all(1, reset.data(), reset.size());
        raw_.restore();
        if (!farewell_.empty()) std::fprintf(stderr, "\r\n\x1b[2m[zero]\x1b[0m %s\r\n", farewell_.c_str());
    }

private:
    Fd sock_;
    sys::RawMode& raw_;
    std::optional<Registration> stdin_reg_, sock_reg_;
    wire::FrameReader<proto::ServerMsg> frames_;
    std::string farewell_;
    bool done_ = false;
};

int attach(const AttachOptions& opt) {
    if (!::isatty(0) || !::isatty(1)) {
        std::fprintf(stderr, "zero: attach needs a terminal (stdin and stdout must be a tty)\n");
        return 1;
    }
    if (const char* inside = std::getenv("ZERO_SESSION"); inside && *inside && !std::getenv("ZERO_NESTED")) {
        std::fprintf(stderr,
                     "zero: you're already inside session '%s'.\n"
                     "      switch with your prefix key + s, or set ZERO_NESTED=1 to nest anyway.\n",
                     inside);
        return 1;
    }
    auto sock = sys::connect_or_spawn_server();
    if (!sock) {
        std::fprintf(stderr, "zero: %s\n", sock.error().c_str());
        return 1;
    }
    {
        const std::string hs = handshake_bytes();
        sys::write_all(sock->get(), hs.data(), hs.size());
        if (auto ok = expect_handshake(sock->get()); !ok) {
            std::fprintf(stderr, "zero: %s\n", ok.error().c_str());
            return 1;
        }
    }

    proto::Hello hello;
    hello.mode = proto::HelloMode::attach;
    hello.size = sys::tty_size(1);
    hello.session = opt.session;
    hello.create = opt.create;
    hello.history = opt.history;
    hello.command = opt.command;
    if (char cwd[PATH_MAX]; ::getcwd(cwd, sizeof cwd)) hello.cwd = cwd;
    if (const char* t = std::getenv("TERM")) hello.term = t;
    if (const char* t = std::getenv("COLORTERM")) hello.colorterm = t;
    send_frame(sock->get(), hello);

    sys::RawMode raw{0};
    if (!raw.active()) {
        std::fprintf(stderr, "zero: couldn't put the terminal in raw mode\n");
        return 1;
    }

    Client::Model model;
    model.prefix = opt.prefix;
    model.size = hello.size;
    const std::string term = hello.term;
    model.notify_style = term == "xterm-kitty" ? "99" : term.starts_with("foot") ? "777" : "9";

    Host host{std::move(*sock), raw};
    jaal::run_options ro;
    ro.default_signal_exit = true;
    jaal::durable<Client> d;
    d.resume = std::move(model);
    return jaal::run<Client>(host, std::move(ro), std::move(d));
}

}  // namespace zero::client
