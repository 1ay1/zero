// Outer: what the program's bytes become on the way to the real terminal.
// The rules that keep zero's bar and mouse safe must hold however the
// bytes are split across reads.

#include <toe/term/update.hpp>

#include "zero/client/outer.hpp"
#include "zero/term/snapshot.hpp"
#include "zt.hpp"

using namespace zero;

namespace {

/// The program's output through a fresh Outer (24 rows: the program has 23),
/// in pieces of `chunk` bytes (0: all at once).
std::string through(std::string_view bytes, std::size_t chunk = 0) {
    client::Outer o;
    (void)o.attach({80, 24}, 0);
    std::string out;
    if (chunk == 0) return o.program(bytes);
    for (std::size_t i = 0; i < bytes.size(); i += chunk) out += o.program(bytes.substr(i, chunk));
    return out;
}

/// What a terminal shows after the bytes (row r, as text).
std::string screen_row(std::string_view bytes, int r) {
    toe::term::Model m{toe::term::Config{}, toe::Extent{80, 24}};
    (void)toe::term::feed_output(m, bytes);
    std::string s;
    for (const auto& c : m.screen.row(toe::Row{r}))
        if (!c.spacer()) term::append_utf8(s, c.cp);
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

}  // namespace

TEST("outer: the program's mouse modes never reach the terminal, however split") {
    const std::string in = "a\x1b[?1000;1006hb\x1b[?1003lc";
    for (std::size_t chunk : {0, 1, 2, 3, 5}) {
        const std::string out = through(in, chunk);
        CHECK(out.find("1000") == std::string::npos && out.find("1006") == std::string::npos && out.find("1003") == std::string::npos);
        CHECK(out.find('a') != std::string::npos && out.find('b') != std::string::npos && out.find('c') != std::string::npos);
    }
}

TEST("outer: ESC ESC doesn't smuggle a sequence past the filter") {
    const std::string out = through("\x1b\x1b[?1000h");
    CHECK(out.find("1000") == std::string::npos);
}

TEST("outer: a malformed CSI passes through without harm") {
    (void)through("\x1b[\x1b[?1000h");
    (void)through("\x1b[12\nx");
    CHECK(through("\x1b[").empty());  // incomplete: held
}

TEST("outer: scroll regions can't take the bar row; invalid ones are ignored") {
    CHECK(through("\x1b[r").find("\x1b[1;23r") != std::string::npos);
    CHECK(through("\x1b[5;0r").find("\x1b[5;23r") != std::string::npos);
    CHECK(through("\x1b[30;40r").find("r") == std::string::npos);   // past the bar: nothing left
    CHECK(through("\x1b[10;5r").find("10;5r") == std::string::npos); // top > bottom: ignored, as a terminal would
    CHECK(through("\x1b[99999999999999r").find("r") == std::string::npos);
}

TEST("outer: absolute moves past the program's rows stop above the bar") {
    const std::string out = through("\x1b[40;5HX");
    CHECK(screen_row(out, 22).find('X') != std::string::npos);
    CHECK(screen_row(out, 23).find('X') == std::string::npos);
}

TEST("outer: a long OSC 52 split in many reads arrives whole") {
    std::string payload(200000, 'A');
    const std::string in = "\x1b]52;c;" + payload + "\x1b\\after";
    const std::string out = through(in, 4096);
    CHECK(out.find("\x1b]52;c;" + payload + "\x1b\\") != std::string::npos);
    CHECK(out.find("after") != std::string::npos);
}

TEST("outer + pass filter: random bytes in random pieces never crash, never pass a mouse mode") {
    // escape-heavy noise: what a broken program or a bad link can send
    std::uint64_t seed = 0x9e3779b97f4a7c15ull;
    const auto rnd = [&] {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        return seed;
    };
    static constexpr std::string_view pieces[] = {"\x1b", "[", "]", "P", "?", ";", "1000", "1006", "h", "l", "r", "H", "\x07",
                                                  "\x1b\\", "m", "9", "\n", "\r", "\t", "⚡", "\xe6\xbc", "c", "J", "3", "B"};
    for (int round = 0; round < 300; ++round) {
        std::string in;
        const int n = 1 + static_cast<int>(rnd() % 400);
        for (int k = 0; k < n; ++k) in += pieces[rnd() % std::size(pieces)];
        client::Outer o;
        (void)o.attach({80, 24}, static_cast<int>(rnd() % 24));
        term::PassFilter f;
        std::string out, passed;
        for (std::size_t i = 0; i < in.size();) {
            const std::size_t len = 1 + rnd() % 37;
            out += o.program(std::string_view(in).substr(i, len));
            f.feed(std::string_view(in).substr(i, len), passed);
            i += len;
        }
        // whatever came out, zero's mouse is still zero's
        toe::term::Model term{toe::term::Config{}, toe::Extent{80, 24}};
        (void)toe::term::feed_output(term, out);
        CHECK(term.screen.mouse_mode() == toe::term::Screen::MouseMode::off);
    }
}

TEST("outer: UTF-8 split anywhere is held together") {
    const std::string in = "héllo ⚡ 漢字";
    for (std::size_t chunk : {1, 2, 3}) CHECK(screen_row(through(in, chunk), 0).find("héllo ⚡ 漢字") != std::string::npos);
}
