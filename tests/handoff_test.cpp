// The hand-off format is FROZEN (zero/server/handoff.hpp): any zero must read
// what any other wrote. These pin it: a fixed hand-off as an older zero
// writes it is read the same way forever, fields a newer zero adds are
// skipped, and a file cut short is refused.

#include "zero/server/handoff.hpp"
#include "zt.hpp"

using namespace zero;

namespace {
std::string rec(std::string_view k, std::string_view v) { return std::string(k) + " " + std::to_string(v.size()) + "\n" + std::string(v) + "\n"; }
}  // namespace

TEST("handoff: a hand-off written by version 1 is read as it was meant") {
    // written by hand, as the first zero with hand-offs writes it -- never regenerate
    const std::string v1 = std::string("zero-handoff 1\n") + rec("listen", "7") + rec("lock", "8") + rec("window", "work") +
                           rec("term", "xterm-kitty") + rec("colorterm", "truecolor") + rec("active", "1") + rec("tab", "") +
                           rec("pane_of", "-1") + rec("layout", "") + rec("name", "") + rec("cwd", "/home/a") + rec("cols", "80") +
                           rec("rows", "24") + rec("pid", "4242") + rec("fd", "9") + rec("screen", "hi\r\n\x1b[1mthere") + rec("tab", "") +
                           rec("pane_of", "-1") + rec("layout", "|50(#1,#2)") + rec("name", "logs") + rec("cwd", "/var/log") +
                           rec("arg", "tail") + rec("arg", "-f") + rec("cols", "120") + rec("rows", "40") + rec("pid", "4243") +
                           rec("fd", "10") + rec("screen", "") + rec("end", "");
    const auto s = handoff::decode(v1);
    CHECK(s.has_value());
    CHECK(s->listen_fd == 7 && s->lock_fd == 8);
    CHECK(s->windows.size() == 1);
    const auto& w = s->windows[0];
    CHECK(w.name == "work" && w.term == "xterm-kitty" && w.colorterm == "truecolor" && w.active == 1);
    CHECK(w.tabs.size() == 2);
    CHECK(w.tabs[0].pid == 4242 && w.tabs[0].fd == 9 && w.tabs[0].saved.cwd == "/home/a");
    CHECK(w.tabs[0].saved.screen == "hi\r\n\x1b[1mthere");  // (bytes, newlines and escapes included, exactly)
    CHECK(w.tabs[0].saved.size.cols == 80 && w.tabs[0].saved.size.rows == 24);
    CHECK(w.tabs[1].saved.name == "logs" && w.tabs[1].saved.layout == "|50(#1,#2)");
    CHECK((w.tabs[1].saved.command == std::vector<std::string>{"tail", "-f"}));
}

TEST("handoff: what encode writes, decode reads back") {
    handoff::State st;
    st.listen_fd = 3;
    st.lock_fd = 4;
    auto& w = st.windows.emplace_back();
    w.name = "x";
    auto& t = w.tabs.emplace_back();
    t.pid = 99;
    t.fd = 5;
    t.saved.screen = std::string("\0\n binary \xff", 12);
    t.saved.command = {"a b", ""};
    w.recent.used = 42;
    w.recent.places = {"x11:4242", "ssh:10.0.0.2|tty:/dev/pts/3"};
    const auto back = handoff::decode(handoff::encode(st));
    CHECK(back.has_value() && back->windows[0].tabs[0].saved.screen == t.saved.screen);
    CHECK(back->windows[0].recent.used == 42 && back->windows[0].recent.places == w.recent.places);  // where you left off survives an upgrade
    CHECK(back->windows[0].tabs[0].saved.command == t.saved.command && back->windows[0].tabs[0].pid == 99);
}

TEST("handoff: nothing a tab or window holds is lost (keys typed, commands, marks, times)") {
    handoff::State st;
    st.resuming = 2;
    auto& w = st.windows.emplace_back();
    w.name = "w";
    w.previous = 1;
    w.created_ms = 1700000000000;
    w.left_ms = 1700000100000;
    w.awaited = 2;
    auto& t = w.tabs.emplace_back();
    t.packed = std::string("\0TOEpk1\x05\x02\x00\n\nbinary\x00\xff", 17);  // (a pack is bytes: NULs, newlines, anything)
    t.fd = 5;
    t.blocks = "3 10 10 11 20 2 0 1700000000001 1700000000999|/home/a\n4 20 20 21 -1 2 -999 1700000001000 0|/home/a b\n";
    t.zone = 3;
    t.osc7 = "file:///home/a";
    t.program = "cargo";
    t.pending = std::string("ls -la\r\x1b[A\0", 12);  // (keys, raw: newlines, escapes, a NUL)
    t.created_ms = 1, t.active_ms = 2, t.unseen_ms = 3, t.left_ms = 4;
    t.bell = 1, t.done = 2, t.focused = 1, t.zoom = 1;
    t.seen_command = 7;
    t.area = {120, 40};
    const auto b = handoff::decode(handoff::encode(st));
    CHECK(b.has_value() && b->resuming == 2);
    const auto& bw = b->windows[0];
    CHECK(bw.previous == 1 && bw.created_ms == w.created_ms && bw.left_ms == w.left_ms && bw.awaited == 2);
    const auto& bt = bw.tabs[0];
    CHECK(bt.blocks == t.blocks && bt.zone == 3 && bt.osc7 == t.osc7 && bt.program == "cargo");
    CHECK(bt.pending == t.pending);  // every byte of a key typed but not yet taken
    CHECK(bt.packed == t.packed);    // ...and of the tab's pack
    CHECK(bt.created_ms == 1 && bt.active_ms == 2 && bt.unseen_ms == 3 && bt.left_ms == 4);
    CHECK(bt.bell == 1 && bt.done == 2 && bt.focused == 1 && bt.zoom == 1 && bt.seen_command == 7);
    CHECK(bt.area.cols == 120 && bt.area.rows == 40);
    // a hand-off from a zero before these fields: read as it was, the rest default
    const std::string v1 = std::string("zero-handoff 1\n") + rec("listen", "7") + rec("window", "old") + rec("active", "0") + rec("tab", "") +
                           rec("fd", "9") + rec("screen", "hi") + rec("end", "");
    const auto o = handoff::decode(v1);
    CHECK(o.has_value() && o->resuming == 0 && o->windows[0].previous == -1 && o->windows[0].tabs[0].pending.empty());
}

TEST("handoff: a newer zero's fields are skipped; a file cut short is refused") {
    const std::string newer = std::string("zero-handoff 1\n") + rec("listen", "7") + rec("someday", "a field from the future") +
                              rec("window", "w") + rec("tab", "") + rec("fd", "9") + rec("tab_color", "mauve") + rec("end", "");
    const auto s = handoff::decode(newer);
    CHECK(s.has_value() && s->windows.size() == 1 && s->windows[0].tabs[0].fd == 9);
    const std::string full = handoff::encode(*s);
    CHECK(!handoff::decode(full.substr(0, full.size() - 8)).has_value());  // no `end`
    CHECK(!handoff::decode("zero-handoff 2\n").has_value());              // not this format
}

TEST("handoff: descriptors that aren't this process's own are refused") {
    const auto with = [](std::string_view listen, std::string_view tab_fd) {
        return std::string("zero-handoff 1\n") + rec("listen", listen) + rec("lock", "-1") + rec("window", "w") + rec("tab", "") +
               rec("fd", tab_fd) + rec("end", "");
    };
    CHECK(handoff::decode(with("7", "9")).has_value());
    CHECK(handoff::decode(with("-1", "-1")).has_value());  // (none: a new shell)
    CHECK(!handoff::decode(with("1", "9")).has_value());   // stdout is not a socket to adopt
    CHECK(!handoff::decode(with("7", "7")).has_value());   // one descriptor, two owners
    CHECK(!handoff::decode(with("7", "0")).has_value());
}

TEST("handoff: a length that wraps is refused, not read") {
    const std::string huge = std::string("zero-handoff 1\n") + "listen 18446744073709551615\n7\n" + rec("end", "");
    CHECK(!handoff::decode(huge).has_value());
}
