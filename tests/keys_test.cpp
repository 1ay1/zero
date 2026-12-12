#include "zero/client/keys.hpp"
#include "zt.hpp"

using namespace zero;

TEST("prefix: every encoding a terminal (or the program's mode) can produce") {
    CHECK(keys::match_prefix("\x02", 'b') == 1);                          // legacy
    CHECK(keys::match_prefix("\x1b[98;5u", 'b') == sizeof("\x1b[98;5u") - 1);                    // kitty
    CHECK(keys::match_prefix("\x1b[98;5:1u", 'b') == sizeof("\x1b[98;5:1u") - 1);                 // kitty, press event
    CHECK(keys::match_prefix("\x1b[98:66;5u", 'b') == sizeof("\x1b[98:66;5u") - 1);                // kitty, alternate key
    CHECK(keys::match_prefix("\x1b[98;69u", 'b') == sizeof("\x1b[98;69u") - 1);                   // kitty, ctrl + num lock
    CHECK(keys::match_prefix("\x1b[27;5;98~", 'b') == sizeof("\x1b[27;5;98~") - 1);                // xterm modifyOtherKeys (vim, neovim)
    CHECK(keys::match_prefix("\x1b[98;5:3u", 'b') == 0);                  // a release is not a press
    CHECK(keys::match_prefix("\x1b[98;7u", 'b') == 0);                    // ctrl+alt+b is not the prefix
    CHECK(keys::match_prefix("\x1b[97;5u", 'b') == 0);                    // ctrl+a
    CHECK(keys::match_prefix("\x1b[27;5;97~", 'b') == 0);
    CHECK(keys::match_prefix("\x1b[98;5", 'b') == 0);                     // incomplete: not yet
}

TEST("decode: ESC then a control key, in one read, is Alt+Ctrl+letter (esc ⌃B typed fast)") {
    std::string rest;
    const auto ks = keys::decode("\x1b\x02", rest, true);
    CHECK(ks.size() == 1 && rest.empty());
    CHECK(ks.size() == 1 && ks[0].cp == U'b' && ks[0].ctrl && ks[0].alt);
    const auto enter = keys::decode("\x1b\r", rest, true);  // (Alt+Enter stays itself)
    CHECK(enter.size() == 1 && !enter[0].ctrl);
}

TEST("decode: kitty report-all keys give what was typed, shifted") {
    std::string rest;
    // "?" is shift+/: code 47, then its shifted key (flag 4), or its text (flag 16)
    auto ks = keys::decode("\x1b[47:63;2u", rest, true);
    CHECK(ks.size() == 1 && ks[0].cp == U'?' && !ks[0].shift);
    ks = keys::decode("\x1b[47;2;63u", rest, true);
    CHECK(ks.size() == 1 && ks[0].cp == U'?');
    ks = keys::decode("\x1b[92:124;2;124u", rest, true);  // |
    CHECK(ks.size() == 1 && ks[0].cp == U'|');
    ks = keys::decode("\x1b[120u", rest, true);  // a plain x
    CHECK(ks.size() == 1 && ks[0].cp == U'x' && !ks[0].shift);
    ks = keys::decode("\x1b[120;5u", rest, true);  // ctrl+x stays ctrl+x
    CHECK(ks.size() == 1 && ks[0].cp == U'x' && ks[0].ctrl);
    CHECK(keys::lookup(U'?') == keys::Action::help);
}

TEST("decode: modifier-only kitty events are not keys") {
    std::string rest;
    CHECK(keys::decode("\x1b[57442;5u", rest, true).empty());  // left ctrl, alone
    CHECK(keys::decode("\x1b[57441;2u", rest, true).empty());  // left shift
    const auto ks = keys::decode("\x1b[57442;5u" "d", rest, true);
    CHECK(ks.size() == 1 && ks[0].cp == U'd');
    const auto mok = keys::decode("\x1b[27;5;98~", rest, true);  // modifyOtherKeys ctrl+b
    CHECK(mok.size() == 1 && mok[0].cp == U'b' && mok[0].ctrl);
}
