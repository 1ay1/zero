#include "zero/client/client.hpp"
#include "zero/sys/sys.hpp"
#include "zt.hpp"

using namespace zero;

TEST("sys: a file:// host is this machine when it's unnamed, localhost, or its name -- any case, with or without its domain") {
    CHECK(sys::same_host("", "box"));
    CHECK(sys::same_host("localhost", "box"));
    CHECK(sys::same_host("LocalHost", "box"));
    CHECK(sys::same_host("box", "box"));
    CHECK(sys::same_host("BOX", "box"));
    CHECK(sys::same_host("box.lan", "box"));
    CHECK(sys::same_host("box", "box.example.com"));
    CHECK(sys::same_host("Mac.local", "mac.local"));
    CHECK(!sys::same_host("other", "box"));
    CHECK(!sys::same_host("boxy", "box"));
    CHECK(!sys::same_host("other.lan", "box.lan"));
    CHECK(sys::same_host("other", ""));  // (our own name unknown: nothing to tell them apart by)
    CHECK(sys::is_this_host(sys::host_name()));
}

TEST("client: a pen read back with a 24-bit colour in it is a truecolor terminal, however it spells one") {
    using client::says_truecolor;
    CHECK(says_truecolor("\x1bP1$r0;48:2::1:2:3m\x1b\\"));  // xterm, foot
    CHECK(says_truecolor("\x1bP1$r48:2:1:2:3m\x1b\\"));     // kitty
    CHECK(says_truecolor("\x1bP1$r0;48;2;1;2;3m\x1b\\"));
    CHECK(says_truecolor("\x1bP1$r0;1;48;2;1;2;3;4m\x1b\\"));
    CHECK(!says_truecolor("\x1bP1$r0m\x1b\\"));             // it knows the question, and kept no such colour
    CHECK(!says_truecolor("\x1bP1$r0;48;5;16m\x1b\\"));     // ...or kept the nearest of its 256
    CHECK(!says_truecolor("\x1bP1$r0;48;2;1;2;30m\x1b\\"));
    CHECK(!says_truecolor("\x1bP1$r0;148;2;1;2;3m\x1b\\"));
    CHECK(!says_truecolor("\x1bP0$r\x1b\\"));
    CHECK(!says_truecolor("\x1b]11;rgb:1e1e/1e1e/2e2e\x1b\\"));
    CHECK(client::truecolor_by_name("kitty(0.42.1)"));
    CHECK(client::truecolor_by_name("iTerm2 3.5.0"));
    CHECK(!client::truecolor_by_name("XTerm(390)"));
    CHECK(!client::truecolor_by_name(""));
}
