// One-shot commands: talk to the server, print, exit. No raw mode, no loop.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <poll.h>
#include <unistd.h>

#include "zero/client/hosts.hpp"
#include "zero/client/settings.hpp"
#include "zero/oneshot.hpp"
#include "zero/sys/sys.hpp"
#include "zero/ui/overlay.hpp"
#include "zero/ui/theme.hpp"

namespace zero::oneshot {

namespace {

std::string handshake_bytes() {
    std::string h(proto::kMagic, sizeof proto::kMagic);
    const auto fp = wire::to_le(proto::kFingerprint);
    h.append(reinterpret_cast<const char*>(&fp), sizeof fp);
    return h;
}

std::int64_t now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

class Conn {
public:
    static std::expected<Conn, std::string> open(bool spawn) {
        auto path = sys::socket_path();
        if (!path) return std::unexpected(path.error());
        auto fd = spawn ? sys::connect_or_spawn_server() : sys::connect_unix(*path);
        if (!fd) return std::unexpected(spawn ? fd.error() : std::string("no server running"));
        Conn c{std::move(*fd)};
        const std::string hs = handshake_bytes();
        sys::write_all(c.fd_.get(), hs.data(), hs.size());
        std::string got;
        while (got.size() < 16) {
            auto r = c.read_some(2000);
            if (!r) return std::unexpected(r.error());
            got += *r;
        }
        if (got.substr(0, 16) != hs) return std::unexpected(std::string("the running server is a different zero version"));
        c.frames_.feed(std::string_view(got).substr(16));
        proto::Hello h;
        h.mode = proto::HelloMode::query;
        h.size = sys::tty_size(1);
        c.send(h);
        return c;
    }

    void send(const proto::ClientMsg& m) {
        std::string f;
        wire::append_frame(f, m);
        sys::write_all(fd_.get(), f.data(), f.size());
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
    std::expected<proto::Windows, std::string> sync(int* errors = nullptr) {
        send(proto::List{});
        for (;;) {
            auto m = next();
            if (!m) return std::unexpected(m.error());
            if (auto* s = std::get_if<proto::Windows>(&*m)) return std::move(*s);
            if (auto* n = std::get_if<proto::Notice>(&*m)) {
                const bool bad = n->level == proto::Level::error;
                if (bad && errors) ++*errors;
                std::fprintf(bad ? stderr : stdout, "%s%s\x1b[0m\n", bad ? "\x1b[31mzero: " : "\x1b[32m✓ ",
                             n->text.c_str());
            }
        }
    }

private:
    explicit Conn(Fd fd) : fd_{std::move(fd)} {}

    std::expected<std::string, std::string> read_some(int ms) {
        pollfd p{fd_.get(), POLLIN, 0};
        if (::poll(&p, 1, ms) <= 0) return std::unexpected(std::string("server didn't answer"));
        char buf[65536];
        const ssize_t n = ::read(fd_.get(), buf, sizeof buf);
        if (n <= 0) return std::unexpected(std::string("server closed the connection"));
        return std::string(buf, static_cast<std::size_t>(n));
    }

    Fd fd_;
    wire::FrameReader<proto::ServerMsg> frames_;
};

int fail(const std::string& e) {
    std::fprintf(stderr, "zero: %s\n", e.c_str());
    return 1;
}

}  // namespace

/// The machines zero ssh has taken you to, and how to get back.
void print_machines() {
    const auto hosts = client::load_hosts();
    for (const auto& k : hosts)
        std::printf("\x1b[36m⇄\x1b[0m \x1b[1m%s\x1b[0m  \x1b[2m%s%s · zero ssh %s%s%s\x1b[0m\n", k.host.c_str(),
                    k.window.empty() ? "" : (k.window + " · ").c_str(), client::ago_text(k.last_ms).c_str(), k.host.c_str(),
                    k.window.empty() ? "" : " ", k.window.c_str());
}

namespace {
std::string clean(std::string s) {
    for (char& ch : s)
        if (ch == '\t' || ch == '\n' || ch == '\r') ch = ' ';
    return s;
}
}  // namespace

int list(bool tsv) {
    auto c = Conn::open(false);
    if (tsv) {
        // W  name  tabs  terminals-showing-it  last-active-ms
        // T  label program cwd  last-lines (its screen's last few lines, \n as "\n"; older readers ignore it)
        if (!c) return c.error() == "no server running" ? 0 : fail(c.error());
        c->send(proto::Watch{true});  // (the listing then carries each tab's screen)
        auto s = c->sync();
        if (!s) return fail(s.error());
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
                std::string t = text(r).substr(0, 160);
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
    if (!c) {
        if (c.error() == "no server running") {
            std::printf("\x1b[2mno windows\x1b[0m\n");
            print_machines();
            return 0;
        }
        return fail(c.error());
    }
    auto s = c->sync();
    if (!s) return fail(s.error());
    const auto w = sys::tty_size(1).cols;
    ui::use_palette(ui::palette_of(client::Settings::load().theme()));  // (in your theme)
    std::fputs(ui::table(*s, ::isatty(1) ? w : 100, now_ms()).c_str(), stdout);
    print_machines();
    return 0;
}

int kill(const std::string& name) {
    if (name.empty()) return fail("which window? (zero close <name>)");
    auto c = Conn::open(false);
    if (!c) return fail(c.error());
    int errors = 0;
    c->send(proto::Close{0, name});
    auto s = c->sync(&errors);
    if (!s) return fail(s.error());
    if (!errors) std::printf("\x1b[32m✓\x1b[0m closed window %s\n", name.c_str());
    return errors ? 1 : 0;
}

int rename(const std::string& from, const std::string& to) {
    if (from.empty() || to.empty()) return fail("usage: zero rename <from> <to>");
    auto c = Conn::open(false);
    if (!c) return fail(c.error());
    int errors = 0;
    c->send(proto::Rename{0, from, to});
    auto s = c->sync(&errors);
    if (!s) return fail(s.error());
    if (!errors) std::printf("\x1b[32m✓\x1b[0m %s → %s\n", from.c_str(), to.c_str());
    return errors ? 1 : 0;
}

int create_detached(const std::string& name, const std::vector<std::string>& command, const std::string& cwd) {
    auto c = Conn::open(true);
    if (!c) return fail(c.error());
    int errors = 0;
    c->send(proto::NewWindow{name, cwd, command});
    auto s = c->sync(&errors);
    if (!s) return fail(s.error());
    return errors ? 1 : 0;
}

int kill_server() {
    auto c = Conn::open(false);
    if (!c) return fail(c.error());
    c->send(proto::Shutdown{});
    for (;;) {
        auto m = c->next(2000);
        if (!m) break;  // connection closed: the server is gone
    }
    std::printf("\x1b[32m✓\x1b[0m server stopped\n");
    return 0;
}

}  // namespace zero::oneshot
