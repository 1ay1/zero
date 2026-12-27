// Outer: what the program's bytes become on the way to the real terminal.
// The rules that keep zero's bar and mouse safe must hold however the
// bytes are split across reads.

#include <maya/runtime.hpp>  // maya::SharedTty::reset_modes: what leaving sends
#include <toe/term/paint.hpp>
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
        if (!c.spacer()) toe::term::append_utf8(s, c.cp);
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

}  // namespace

// ── the keyboard: never left in a state your keys don't work in ───────────────────────

namespace {
/// A terminal that took `bytes`: what its keys send now.
struct KeyState {
    int kitty = 0, mok = 0;
    std::size_t depth = 0;  // kitty levels pushed on its current screen
};
KeyState keys_after(std::string_view bytes) {
    toe::term::Model m{toe::term::Config{}, toe::Extent{80, 24}};
    (void)toe::term::feed_output(m, bytes);
    return {m.screen.kitty_keyboard_flags(), m.screen.modify_other_keys(),
            m.screen.kitty_keyboard_stack(m.screen.on_alt_screen()).size() - 1};
}
}  // namespace

TEST("outer: a program's keyboard modes reach the terminal as plain sets, never pushes") {
    for (std::size_t chunk : {0, 1, 3, 7}) {
        const std::string out = through("\x1b[>11u\x1b[>4;2mhello", chunk);
        CHECK(out.find("\x1b[>11u") == std::string::npos);  // no push
        const KeyState k = keys_after(out);
        CHECK(k.kitty == 11 && k.mok == 2 && k.depth == 0);  // ...but the keys work as the program asked
    }
}

TEST("outer: an editor that dies on the alternate screen leaves the shell's keys alone") {
    // the shell is plain; an editor pushes kitty flags and modifyOtherKeys,
    // then is killed -- no pop, no reset -- and the shell's screen comes back
    const std::string out = through("\x1b[?1049h\x1b[>31u\x1b[>4;2m~\x1b[?1049l$ ");
    const KeyState k = keys_after(out);
    CHECK(k.kitty == 0);  // Esc is Esc again
    CHECK(k.depth == 0);
}

TEST("outer: however many levels a program pushes, the terminal holds none of them") {
    std::string in;
    for (int i = 0; i < 50; ++i) in += "\x1b[>" + std::to_string(i % 31 + 1) + "u";
    in += "\x1b[<3u";
    const std::string out = through(in, 5);
    CHECK(keys_after(out).depth == 0);
    CHECK(keys_after(out + std::string(maya::SharedTty::reset_modes())).kitty == 0);
}

TEST("outer: leaving gives the keys back -- kitty flags and modifyOtherKeys off") {
    const std::string out = through("\x1b[>1u\x1b[>4;2m");
    const KeyState k = keys_after(out + std::string(maya::SharedTty::reset_modes()));
    CHECK(k.kitty == 0 && k.mok == 0 && k.depth == 0);
}

TEST("outer: keyboard queries are the emulator's to answer, never the terminal's") {
    const std::string out = through("\x1b[?u\x1b[>4;2m");
    CHECK(out.find("\x1b[?u") == std::string::npos);
}

TEST("outer: the program's mouse modes never reach the terminal, however split") {
    const std::string in = "a\x1b[?1000;1006hb\x1b[?1003lc";
    for (std::size_t chunk : {0, 1, 2, 3, 5}) {
        const std::string out = through(in, chunk);
        CHECK(out.find("1000") == std::string::npos && out.find("1006") == std::string::npos && out.find("1003") == std::string::npos);
        CHECK(out.find('a') != std::string::npos && out.find('b') != std::string::npos && out.find('c') != std::string::npos);
    }
}

TEST("outer: a ConPTY's win32-input-mode request never reaches the terminal (Backspace stays DEL)") {
    // every Windows tab's ConPTY asks its host for ?9001h as it starts;
    // passed on, the console zero reads would start sending key records
    for (std::size_t chunk : {0, 1, 4}) {
        const std::string out = through("\x1b[?9001h\x1b[?2004hPS> \x1b[?9001;25l", chunk);
        CHECK(out.find("9001") == std::string::npos);
        CHECK(out.find("PS> ") != std::string::npos);
        CHECK(out.find("2004") != std::string::npos);  // the rest of the request still goes
    }
}

TEST("outer: focus reports are zero's -- a program switching them (vim, as it exits) never reaches the terminal") {
    for (std::size_t chunk : {0, 1, 3}) {
        const std::string out = through("\x1b[?1004hvim\x1b[?1004;2004l$ ", chunk);
        CHECK(out.find("1004") == std::string::npos);
        CHECK(out.find("\x1b[?2004l") != std::string::npos);
        CHECK(out.find("vim") != std::string::npos && out.find("$ ") != std::string::npos);
    }
}

TEST("outer: a ConPTY's echo (cursor hide/show, CUP on the row) leaves a floating bar where it is") {
    client::Outer o;
    (void)o.attach({80, 24}, 0);
    (void)o.place_bar();
    o.ack_bar();
    CHECK(o.bar_floating());
    // ConPTY wraps each frame in ?25l ... ?25h and places the cursor with CUP
    for (const std::string_view echo : {"\x1b[?25l\x1b[93mq\x1b[m\x1b[?25h", "\x1b[?25l\x1b[1;3H\x1b[K\x1b[?25h",
                                         "\x1b[?25lab\x1b[1G\x1b[2Cx\x1b[?12l\x1b[?25h"}) {
        CHECK(o.program(echo) == echo);  // passed as it is: no lift, no repaint
        CHECK(o.bar_floating() && !o.bar_damaged());
    }
    // ...but a move to another row, or a newline, still lifts it
    client::Outer p;
    (void)p.attach({80, 24}, 0);
    (void)p.place_bar();
    p.ack_bar();
    CHECK(p.program("\x1b[?25l\x1b[3;1Hx") != "\x1b[?25l\x1b[3;1Hx");
    CHECK(!p.bar_floating());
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

TEST("outer: a program frame that ends inside zero's frame doesn't end it first") {
    // agentty's redraw ends ...\e[J\e[?2026l: the \e[J takes the bar's row
    // with it, and zero repaints the bar after. A terminal must never be let
    // draw between the two -- one frame, closed after the bar.
    client::Outer o;
    (void)o.attach({80, 24}, 0);
    std::string body = o.program("\x1b[?2026hredraw\x1b[J\x1b[?2026l");
    body += o.ui_begin() + "\x1b[24;1HBAR" + o.ui_end();
    const std::string out = o.frame(body);
    const auto first_close = out.find("\x1b[?2026l");
    CHECK(first_close != std::string::npos && first_close > out.find("BAR"));
    CHECK(out.find("\x1b[?2026l", first_close + 1) == std::string::npos);
    // ...and a program still mid-frame keeps its frame open past zero's drawing
    std::string mid = o.program("\x1b[?2026hhalf");
    mid += o.ui_begin() + "\x1b[24;1HBAR" + o.ui_end();
    CHECK(o.frame(mid).find("\x1b[?2026l") == std::string::npos);
    // ...and every program frame still closes: a close followed by its next
    // frame (opened in the same read, ended in a later one) is the program's
    client::Outer p;
    (void)p.attach({80, 24}, 0);
    std::string two = p.program("\x1b[?2026hone\x1b[?2026l\x1b[?2026htwo");
    two += p.ui_begin() + "\x1b[24;1HBAR" + p.ui_end();
    const std::string out2 = p.frame(two);
    std::string next = p.frame(p.program(" done\x1b[?2026l"));
    toe::term::Model t{toe::term::Config{}, toe::Extent{80, 24}};
    (void)toe::term::feed_output(t, out2 + next);
    CHECK(!t.screen.sync_active());
    CHECK(next.find("zero:fe") == std::string::npos && out2.find("zero:fe") == std::string::npos);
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
