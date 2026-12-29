// One window, several terminals, headless: every byte the server sends each of
// them is drawn on a terminal of its size (toe), so what is checked is what
// each would show, when, and what it cost.

#include <chrono>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <toe/term/paint.hpp>
#include <toe/term/update.hpp>

#include "zero/server/server.hpp"
#include "zt.hpp"

using namespace zero;
using server::Server;

namespace {

struct Shared {
    struct Seat {
        toe::term::Model term;
        wire::FrameReader<proto::ServerMsg> frames;
        std::size_t bytes = 0;
        bool wiped = false;  // its whole screen was cleared
        std::optional<proto::Restarting> restarting = {};
        std::optional<proto::HistoryView> view = {};  // the last history it was sent
    };
    Server::Model m;
    std::map<ClientId, Seat> seats;
    std::vector<std::pair<TabId, std::string>> typed;  // what reached each shell
    int resizes = 0;
    std::int64_t now = 1'800'000'000'000;

    void run(const Server::Cmd& c) {
        if (const auto* b = std::get_if<Server::Cmd::Batch>(&c.inner)) {
            for (const auto& x : b->cmds) run(x);
        } else if (const auto* t = std::get_if<server::ToClient>(&c.inner)) {
            const auto it = seats.find(t->id);
            if (it == seats.end()) return;
            Seat& s = it->second;
            s.frames.feed(t->frames);
            for (auto msg = s.frames.next(); msg && *msg; msg = s.frames.next())
                if (const auto* r = std::get_if<proto::Restarting>(&**msg)) {
                    s.restarting = *r;
                } else if (const auto* h = std::get_if<proto::HistoryView>(&**msg)) {
                    s.view = *h;
                } else if (const auto* o = std::get_if<proto::Output>(&**msg)) {
                    s.bytes += o->bytes.size();
                    s.wiped = s.wiped || o->bytes.find("\x1b[2J") != std::string::npos;
                    (void)toe::term::feed_output(s.term, o->bytes);
                }
        } else if (const auto* p = std::get_if<server::ToPty>(&c.inner)) {
            typed.emplace_back(p->id, p->bytes);
        } else if (std::holds_alternative<server::SizePty>(c.inner)) {
            ++resizes;
        }
    }
    void from(ClientId id, proto::ClientMsg msg) { run(Server::update(m, server::FromClient{id, std::move(msg), ++now})); }
    void prints(TabId t, std::string bytes) { run(Server::update(m, server::PtyData{t, std::move(bytes), ++now})); }
    void tick() { run(Server::update(m, server::Tick{})); }
    /// The cursor stays where it is for a while: what a smaller terminal shows has gone to it.
    void rests(TabId t) {
        for (int k = 0; k < 3; ++k) now += 200, prints(t, "\x1b[m");
    }
    ClientId sit(std::uint32_t n, proto::Size size, bool fullscreen = false) {
        const ClientId id{n};
        m.state_path = "/nonexistent/zero-test.state";
        seats.emplace(id, Seat{toe::term::Model({}, toe::Extent{size.cols, size.rows}), {}, 0, false, {}});
        run(Server::update(m, server::Accepted{id, ++now}));
        proto::Hello h;
        h.size = size;
        h.window = "w";
        h.cwd = "/tmp";
        h.fullscreen = fullscreen;
        from(id, h);
        tick();
        return id;
    }
    TabId tab(ClientId id) const { return m.clients.at(id).tab; }
    std::string row(ClientId id, int r) const {
        std::string s;
        for (const auto& c : seats.at(id).term.screen.row(toe::Row{r})) {
            if (c.cp == 0 || c.cp == ' ') s += ' ';
            else toe::term::append_utf8(s, c.cp);
        }
        while (!s.empty() && s.back() == ' ') s.pop_back();
        return s;
    }
    void measure() {
        for (auto& [_, s] : seats) s.bytes = 0, s.wiped = false;
        resizes = 0;
        typed.clear();
    }
};

std::string filled(int rows) {
    std::string s;
    for (int k = 0; k < rows; ++k) s += "line " + std::to_string(k) + " of a screen with something on every row\r\n";
    return s + "$ ";
}

}  // namespace

TEST("shared: a mirror shows a key's echo with it, and costs what changed, not a screen") {
    Shared w;
    const ClientId small = w.sit(1, {70, 16}), big = w.sit(2, {100, 30});
    w.from(big, proto::Input{"x"});
    w.prints(w.tab(big), filled(28));
    w.tick(), w.tick();
    w.measure();
    w.now += 100;  // (a person's key: not within a millisecond of the last output)
    w.prints(w.tab(big), "KEY");
    CHECK(w.row(small, 15).ends_with("$ KEY"));  // (no tick: with the key)
    w.tick();
    std::printf("     a key echoed: %zu bytes to the mirror, %zu to the one in use\n", w.seats.at(small).bytes, w.seats.at(big).bytes);
    CHECK(w.seats.at(small).bytes < 600);
    // a flood is still a picture a tick, not one a read
    w.measure();
    for (int k = 0; k < 200; ++k) w.prints(w.tab(big), "flood " + std::to_string(k) + "\r\n");
    CHECK(w.seats.at(small).bytes < 8000);
    w.tick();
    CHECK(w.row(small, 14) == "flood 199");
}

TEST("shared: a mirror's rows are right after anything: scrolls, clears, wide glyphs, the alternate screen, a resize") {
    Shared w;
    const ClientId small = w.sit(1, {70, 16}), big = w.sit(2, {100, 30});
    w.from(big, proto::Input{"x"});
    const auto same = [&] {
        w.tick(), w.tick();
        w.rests(w.tab(big));
        const auto& t = w.m.tabs.at(w.tab(big)).term()->screen;
        const int off = w.m.clients.at(small).mirror.view.top;
        if (t.cursor().row.v < off || t.cursor().row.v >= off + 16) return false;
        for (int r = 0; r < 16; ++r)
            for (int c = 0; c < 70; ++c) {
                const auto a = t.row(toe::Row{r + off})[static_cast<std::size_t>(c)].cp, b = w.seats.at(small).term.screen.row(toe::Row{r})[static_cast<std::size_t>(c)].cp;
                if ((a ? a : U' ') != (b ? b : U' ')) return false;
            }
        return true;
    };
    for (const char* s : {"one\r\ntwo\r\n", "\x1b[2J\x1b[Htop", "\x1b[29;1Hbottom\x1b[5;1H", "漢字漢字\r\n", "\x1b[3;10r\x1b[3;1H\x1b[2Mxx\x1b[r", "\x1b[?1049h\x1b[Halt",
                          "\x1b[20;1Hmore", "\x1b[?1049l", "\x1b[3J\x1b[H\x1b[Jend"}) {
        w.prints(w.tab(big), filled(12));
        CHECK(same());
        w.prints(w.tab(big), s);
        CHECK(same());
    }
    w.from(big, proto::Resize{{90, 24}, 0});
    CHECK(same());
}

TEST("shared: a split tab on two terminals of one size is in step on both; on a smaller one it is drawn inside it") {
    Shared w;
    const ClientId twin = w.sit(1, {100, 30}), small = w.sit(2, {60, 16}), big = w.sit(3, {100, 30});
    w.from(big, proto::Split{false, {}});
    w.tick(), w.tick();
    const TabId pane = w.m.tabs.rbegin()->first;
    w.prints(pane, filled(10));
    w.tick(), w.tick();
    w.measure();
    w.prints(pane, "echo");
    w.tick(), w.tick();
    std::printf("     a key echoed in a split: %zu bytes in use, %zu same size, %zu smaller\n", w.seats.at(big).bytes, w.seats.at(twin).bytes,
                w.seats.at(small).bytes);
    CHECK(!w.seats.at(twin).wiped && !w.seats.at(small).wiped);
    CHECK(w.seats.at(twin).bytes < 1000 && w.seats.at(small).bytes < 1000);
    for (int r = 0; r < 30; ++r) CHECK(w.row(twin, r) == w.row(big, r));
    // the smaller: the left of the tab, cut at its edge -- nothing past it drawn over what's there
    bool cut = true;
    const auto& b = w.seats.at(big).term.screen;
    const auto& s = w.seats.at(small).term.screen;
    for (int r = 0; r < 16; ++r)
        for (int c = 0; c < 60; ++c) {
            const auto x = b.row(toe::Row{r})[static_cast<std::size_t>(c)].cp, y = s.row(toe::Row{r})[static_cast<std::size_t>(c)].cp;
            if ((x ? x : U' ') != (y ? y : U' ')) cut = false;
        }
    CHECK(cut);
}

TEST("shared: a split tab's pictures show on a smaller terminal, where they are, cut at its edge, sent once") {
    Shared w;
    const ClientId small = w.sit(1, {60, 16}), big = w.sit(2, {100, 30});
    for (const ClientId id : {small, big}) {
        w.seats.at(id).term.screen.set_cell_size(10, 20);
        w.from(id, proto::Pixels{10, 20, true});
    }
    const TabId left = w.tab(big);
    w.from(big, proto::Split{false, {}});  // (50 columns, the border, 49)
    w.tick(), w.tick();
    const TabId right = w.m.tabs.rbegin()->first;
    CHECK(right != left && !w.m.clients.at(small).synced);
    const auto draws = [&](ClientId id) { return w.seats.at(id).term.screen.picture_draws(); };
    const std::string pic = "\x1b_Ga=T,f=24,s=2,v=1,i=9,c=3,r=2,q=2;/wAA/wAA\x1b\\";
    w.prints(right, "\x1b[3;5H" + pic);
    w.tick(), w.tick();
    CHECK(draws(big).size() == 1 && draws(small).size() == 1);
    if (draws(big).size() == 1 && draws(small).size() == 1) {
        const auto a = draws(big).front(), b = draws(small).front();
        CHECK(a.row == b.row && a.col == b.col && a.width == b.width && a.height == b.height);
    }
    // more text: the picture isn't sent again, nor taken off and put back
    w.measure();
    w.prints(right, "\x1b[5;1Htext");
    w.tick(), w.tick();
    CHECK(draws(small).size() == 1 && w.seats.at(small).bytes < 600);
    CHECK(w.seats.at(small).term.screen.cursor().row.v == w.seats.at(big).term.screen.cursor().row.v);
    // past the terminal's right edge: not there; across it: cut
    w.prints(right, "\x1b_Ga=d,d=a\x1b\\\x1b[3;20H" + pic + "\x1b[1;1H");
    w.tick(), w.tick();
    CHECK(draws(big).size() == 1 && draws(small).empty());
    w.prints(right, "\x1b_Ga=d,d=a\x1b\\\x1b[3;9H" + pic + "\x1b[1;1H");  // (columns 58 to 60)
    w.tick(), w.tick();
    CHECK(draws(big).size() == 1 && draws(small).size() == 1);
    if (draws(small).size() == 1) CHECK(draws(small).front().col == 58 && draws(small).front().width <= 20);
    // the smaller one's view goes down with the cursor: the picture goes out at its top, and is back
    w.prints(right, "\x1b[30;1H");
    w.tick(), w.tick();
    CHECK(draws(small).empty() && draws(big).size() == 1);
    w.prints(right, "\x1b[1;1H");
    w.rests(right);
    CHECK(draws(small).size() == 1);
    // the cursor goes past its right edge: the view goes along, the picture with its text -- whole now
    w.prints(right, "\x1b[1;30H");
    w.tick(), w.tick();
    const int left_by = w.m.clients.at(small).mirror.view.left;
    CHECK(left_by > 0 && draws(small).size() == 1);
    if (draws(small).size() == 1) CHECK(draws(small).front().col == 58 - left_by && draws(small).front().width == draws(big).front().width);
    // the program takes it off: gone from both; the split closes: nothing left over
    w.prints(right, "\x1b_Ga=d,d=a\x1b\\");
    w.tick(), w.tick();
    CHECK(draws(small).empty() && draws(big).empty());
    w.prints(right, "\x1b[3;1H" + pic);
    w.tick(), w.tick();
    CHECK(draws(small).size() == 1);
    w.run(Server::update(w.m, server::PtyClosed{right}));
    w.tick(), w.tick();
    CHECK(draws(small).empty() && draws(big).empty());
}

TEST("shared: two people typing at once: every key arrives in order, and the tab isn't resized at each") {
    Shared w;
    // (a minute ago: the server's ticks go by the real clock)
    w.now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count() - 60'000;
    const ClientId small = w.sit(1, {70, 16}), big = w.sit(2, {100, 30});
    w.now += 10'000;
    w.measure();
    std::string want, got;
    for (int k = 0; k < 40; ++k) {  // (a key each, every 50 ms: two seconds)
        const std::string key(1, static_cast<char>('a' + k % 26));
        w.from(k % 2 ? big : small, proto::Input{key});
        want += key;
        w.now += 49;
    }
    for (const auto& [_, s] : w.typed) got += s;
    std::printf("     40 keys by two: %d resizes\n", w.resizes);
    CHECK(got == want);
    CHECK(w.resizes <= 4);
    // both pause: the tab is the size of the one used last, without another key
    w.tick();
    CHECK(w.m.tabs.at(w.tab(big)).size == proto::Size{100, 30} && w.m.clients.at(big).synced);
    // one of them goes on alone: the tab is its size
    w.now += 2'000;
    w.from(small, proto::Input{"z"});
    CHECK(w.m.tabs.at(w.tab(small)).size == proto::Size{70, 16});
}

TEST("shared: keys go to the tab you see, not to the one another terminal just switched to") {
    for (const bool fullscreen : {false, true}) {
        Shared w;
        const ClientId a = w.sit(1, {80, 24}, fullscreen);
        const TabId one = w.tab(a);
        const ClientId b = w.sit(2, {80, 24}, fullscreen);
        w.from(a, proto::Input{"l"});
        w.from(b, proto::NewTab{"/tmp", {}});
        const TabId two = w.tab(b);
        CHECK(two != one);
        w.typed.clear();
        w.from(a, proto::Input{"s\r"});
        CHECK(w.typed.size() == 1 && w.typed.front().first == one);
        CHECK(w.tab(a) == one);  // (it works there: it stays)
        // each has its own tab now, its own size: neither mirrors the other
        w.from(a, proto::Resize{{90, 20}, 0});
        w.from(b, proto::Input{"x"});
        w.from(a, proto::Resize{{91, 21}, 0});
        CHECK(w.m.tabs.at(one).size == proto::Size{91, 21} && w.m.tabs.at(two).size == proto::Size{80, 24});
        CHECK(w.m.clients.at(a).synced && w.m.clients.at(b).synced);
        // next, from the tab it is on
        w.from(a, proto::Cycle{1});
        CHECK(w.tab(a) == two);
        w.from(a, proto::Cycle{0});
        CHECK(w.tab(a) == one);
    }
}

TEST("shared: a tab closing takes along only those who were on it") {
    Shared w;
    const ClientId a = w.sit(1, {80, 24}), b = w.sit(2, {80, 24});
    const TabId one = w.tab(a);
    w.from(b, proto::NewTab{"/tmp", {}});
    w.from(a, proto::Input{"x"});  // (stays on the first)
    const TabId two = w.tab(b);
    w.from(b, proto::NewTab{"/tmp", {}});
    w.from(a, proto::Input{"x"});
    const TabId three = w.tab(b);
    CHECK(w.tab(a) == one && three != two);
    w.run(Server::update(w.m, server::PtyClosed{three}));  // (b's: it goes to a neighbour, a stays)
    CHECK(w.tab(a) == one && w.m.tabs.contains(w.tab(b)));
    w.from(b, proto::SelectTab{two.v});
    w.from(a, proto::Input{"x"});
    w.run(Server::update(w.m, server::PtyClosed{one}));  // (a's, not the window's newest: never left on a tab that's gone)
    CHECK(w.tab(a) == two && w.tab(b) == two);
}

TEST("shared: after an upgrade each terminal is back on its own tab") {
    Shared w;
    const ClientId a = w.sit(1, {80, 24}), b = w.sit(2, {80, 24});
    const TabId one = w.tab(a);
    w.from(b, proto::NewTab{"/tmp", {}});
    w.from(a, proto::Input{"x"});
    w.run(Server::update(w.m, server::HandoffAsked{"/bin/true"}));
    const auto told = w.seats.at(a).restarting;
    CHECK(told && told->in_use && told->tab_at == 1);
    CHECK(w.seats.at(b).restarting && w.seats.at(b).restarting->in_use && w.seats.at(b).restarting->tab_at == 2);
    w.m.restarting.clear();
    w.run(Server::update(w.m, server::ClientGone{a}));
    const ClientId again{3};
    w.seats.emplace(again, Shared::Seat{toe::term::Model({}, toe::Extent{80, 24}), {}, 0, false, {}});
    w.run(Server::update(w.m, server::Accepted{again, ++w.now}));
    proto::Hello h;
    h.size = {80, 24};
    h.window = "w";
    h.resume = true;
    h.in_use = told && told->in_use;
    h.tab_at = told ? told->tab_at : 0;
    w.from(again, h);
    CHECK(w.tab(again) == one && w.m.clients.at(again).synced);
}

TEST("shared: reading back in one terminal doesn't take the size from the one being typed in, and stays on its text") {
    Shared w;
    const ClientId reader = w.sit(1, {60, 16}, true), typist = w.sit(2, {100, 30}, true);
    const TabId t = w.tab(typist);
    w.from(reader, proto::Input{"x"});
    std::string text;
    for (int k = 0; k < 200; ++k) text += "L" + std::to_string(k) + " " + std::string(static_cast<std::size_t>(k % 5) * 30, 'w') + "\r\n";
    w.prints(t, text + "$ ");
    const auto top = [&] {
        std::string s;
        const auto& v = w.seats.at(reader).view;
        if (v && !v->shot.rows.empty())
            for (const auto& run : v->shot.rows.front()) s += run.text;
        return s.substr(0, s.find(' '));
    };
    // it scrolls back until a line starts its view
    int off = 40;
    for (;; ++off) {
        w.from(reader, proto::Scroll{off, 16, {}, 0, -1, 0});
        if (top().starts_with("L")) break;
    }
    const std::string was = top();
    auto anchor = w.seats.at(reader).view->pushed;
    w.measure();
    // the other types; the reader's view asks for itself again at each output, as its client does
    for (int k = 0; k < 20; ++k) {
        w.now += 1000;
        w.from(typist, proto::Input{"k"});
        CHECK(w.m.tabs.at(t).size == proto::Size{100, 30});
        w.prints(t, "out " + std::to_string(k) + "\r\n");
        w.tick();
        proto::Scroll again{off, 16, {}, 0, -1, anchor};
        again.again = true;
        w.from(reader, again);
        off += static_cast<int>(static_cast<std::int64_t>(w.seats.at(reader).view->pushed - anchor));
        anchor = w.seats.at(reader).view->pushed;
        CHECK(w.m.tabs.at(t).size == proto::Size{100, 30});
        CHECK(top() == was);
        CHECK(w.seats.at(reader).view->offset == off);
    }
    std::printf("     20 keys while another reads back: %d resizes\n", w.resizes);
    CHECK(w.resizes == 1);
    // the sizes going back and forth: still that line, never a row further
    for (int k = 0; k < 6; ++k) {
        w.now += 3000;
        w.from(typist, proto::Resize{{static_cast<std::uint16_t>(k % 2 ? 100 : 47), 30}, 0});
        proto::Scroll again{off, 16, {}, 0, -1, anchor};
        again.again = true;
        w.from(reader, again);
        off += static_cast<int>(static_cast<std::int64_t>(w.seats.at(reader).view->pushed - anchor));
        anchor = w.seats.at(reader).view->pushed;
        CHECK(top() == was);
    }
    // a wheel turn is a use: the tab comes to its size, on the text it read
    w.now += 3000;
    w.from(reader, proto::Scroll{off, 16, {}, 0, -1, anchor});
    CHECK(w.m.tabs.at(t).size == proto::Size{60, 16});
    CHECK(top() == was);
}

TEST("shared: two terminals taking turns scrolling a TUI that clears and reprints its history at each width: both stay on their text") {
    for (const bool synced : {true, false}) {
        Shared w;
        const ClientId a = w.sit(1, {100, 30}, true), b = w.sit(2, {64, 20}, true);
        const TabId t = w.tab(a);
        w.from(a, proto::Input{"x"});
        // what it says, wrapped by itself to the width, a border beside it; the last lines are its own, live
        int spin = 0;
        const auto reprint = [&] {
            const int cols = w.m.tabs.at(t).size.cols;
            std::string s = "\x1b[2J\x1b[3J\x1b[H";
            for (int k = 0; k < 300; ++k) {
                std::string line;
                const auto flush = [&] { s += "\xe2\x94\x82 " + std::exchange(line, {}) + "\r\n"; };
                for (int j = 0; j < 8 + k % 23; ++j) {
                    const std::string word = j == 0 ? "P" + std::to_string(k) + ":" : j % 3 ? "lorem" : "w" + std::to_string(k * 31 + j);
                    if (static_cast<int>(line.size() + word.size()) + 4 > cols) flush();
                    line += word + " ";
                }
                flush();
                s += "\r\n";
            }
            s += "working " + std::to_string(++spin) + "s\r\n> ";
            if (synced) s = "\x1b[?2026h" + s + "\x1b[?2026l";
            return s;
        };
        struct Reader {
            ClientId id;
            int rows, off = 0;
            std::uint64_t pushed = 0;
        };
        Reader ra{a, 30}, rb{b, 20};
        // the client's side of it: the view asked for, and its place moved as the answer says
        const auto take = [&](Reader& r) {
            const auto v = std::exchange(w.seats.at(r.id).view, std::nullopt);
            if (!v) return false;
            if (r.pushed) r.off += static_cast<int>(static_cast<std::int64_t>(v->pushed - r.pushed));
            r.pushed = v->pushed;
            CHECK(v->offset == r.off);
            w.seats.at(r.id).view = v;
            return true;
        };
        const auto ask = [&](Reader& r, int turn) {
            r.off += turn;
            proto::Scroll sc{r.off, static_cast<std::uint16_t>(r.rows), {}, 0, -1, r.pushed};
            sc.again = turn == 0;
            w.seats.at(r.id).view.reset();
            w.from(r.id, sc);
        };
        // the first paragraph that starts in its view
        const auto top = [&](const Reader& r) {
            for (const auto& row : w.seats.at(r.id).view->shot.rows) {
                std::string s;
                for (const auto& run : row) s += run.text;
                if (const auto at = s.find(" P"); at != std::string::npos && at < 6) return std::atoi(s.c_str() + at + 2);
            }
            return -1;
        };
        // the program hears of the new size, and prints in pieces; the views ask for themselves at each
        const auto redraws = [&](std::initializer_list<Reader*> readers) {
            const std::string s = reprint();
            std::map<Reader*, bool> waits;
            for (Reader* r : readers) waits[r] = !w.seats.at(r->id).view;  // (one that scrolled has asked)
            for (std::size_t i = 0; i < s.size(); i += 7000) {
                w.prints(t, s.substr(i, 7000));
                for (Reader* r : readers) {
                    if (waits[r]) continue;
                    ask(*r, 0);
                    waits[r] = !take(*r);
                }
            }
            if (synced)  // the moment it is all there, not at the next tick
                for (Reader* r : readers)
                    if (waits[r]) {
                        CHECK(take(*r));
                        waits[r] = false;
                    }
            w.now += 50;
            w.tick();
            for (Reader* r : readers) {
                if (waits[r]) CHECK(take(*r));
                ask(*r, 0);
                CHECK(take(*r));
            }
        };
        w.prints(t, reprint());
        w.now += 50;
        w.tick();
        for (int k = 0; k < 60; ++k) ask(ra, 3), CHECK(take(ra));
        const int was_a = top(ra);
        CHECK(was_a > 100);
        // the other one's first turn: the tab goes to its width, all of it is printed anew
        ask(rb, 3);
        CHECK(!take(rb));  // (not the old text, cut anew: it is about to go)
        CHECK(w.m.tabs.at(t).size.cols == 64);
        redraws({&ra, &rb});
        CHECK(rb.off < 12);  // (three rows up, not at the top)
        CHECK(std::abs(top(ra) - was_a) <= 1);
        for (int k = 0; k < 40; ++k) ask(rb, 3), CHECK(take(rb));
        const int was_b = top(rb);
        CHECK(was_b > 100 && was_b < 299);
        // and turn about, many times: no creep either
        for (int k = 0; k < 6; ++k) {
            w.now += 3000;
            Reader& r = k % 2 ? rb : ra;
            ask(r, 3), CHECK(!take(r));
            CHECK(w.m.tabs.at(t).size.cols == (k % 2 ? 64 : 100));
            redraws({&ra, &rb});
            ask(r, -3), CHECK(take(r));
            CHECK(std::abs(top(ra) - was_a) <= 1);
            CHECK(std::abs(top(rb) - was_b) <= 1);
        }
        // a program that stops doing that: the view comes all the same
        w.now += 3000;
        ask(rb, 0), CHECK(take(rb));
        ask(ra, 3), ask(rb, 3);
        w.now += 1100;
        w.tick();
        CHECK(take(ra) && take(rb));
        w.now += 3000;
        ask(ra, 0), CHECK(take(ra));
        // its history really cleared: at what there is, not stuck
        w.now += 3000;
        w.prints(t, "\x1b[2J\x1b[3J\x1b[Hgone\r\n");
        ask(ra, 0);
        w.now += 3000;
        ask(ra, 0);
        CHECK(w.seats.at(a).view && w.seats.at(a).view->offset == 0);
    }
}

TEST("shared: a smaller terminal's view stays put while a program draws all over the screen") {
    Shared w;
    const ClientId small = w.sit(1, {70, 16}), big = w.sit(2, {100, 40});
    const TabId t = w.tab(big);
    w.from(big, proto::Input{"x"});
    w.prints(t, filled(60));
    w.tick(), w.tick();
    int moves = 0;
    std::string last = w.row(small, 3);
    const auto look = [&] {
        if (w.row(small, 3) != last) ++moves;
        last = w.row(small, 3);
    };
    // a live region redrawn in pieces: up, its rows, and down again (each piece a read of its own)
    for (int k = 0; k < 20; ++k) {
        w.now += 40;
        w.prints(t, "\x1b[5;1H* working " + std::to_string(k));
        look();
        w.now += 5;
        w.prints(t, "\x1b[40;3H");
        look();
    }
    std::printf("     20 redraws: the view moved %d times\n", moves);
    CHECK(moves == 0);
    // the cursor stays up there: the view goes to it
    w.prints(t, "\x1b[2;1Hhere!");
    w.rests(t);
    bool seen = false;
    for (int r = 0; r < 16; ++r) seen = seen || w.row(small, r).starts_with("here!");
    CHECK(seen);
}

TEST("shared: what's typed past a narrower terminal's edge is seen there") {
    for (const bool split : {false, true}) {
        Shared w;
        const ClientId small = w.sit(1, {40, 16}), big = w.sit(2, {100, 30});
        TabId t = w.tab(big);
        w.from(big, proto::Input{"x"});
        if (split) {
            w.from(big, proto::Split{true, {}});
            t = w.m.tabs.rbegin()->first;
        }
        w.tick(), w.tick();
        w.prints(t, "\x1b[H\x1b[2J$ " + std::string(70, 'a') + "漢字THE-END");
        w.tick(), w.tick();
        const auto cur = w.seats.at(small).term.screen.cursor();
        CHECK(w.row(small, cur.row.v).ends_with("THE-END"));
        CHECK(cur.col.v < 40);
        // the next line begins at the left again
        w.prints(t, "\r\n$ ");
        w.rests(t);
        bool home = false;
        for (int r = 0; r < 16; ++r) home = home || w.row(small, r).starts_with("$ aaa");
        CHECK(home);
    }
}

TEST("shared: a mirror that switches between inline and fullscreen is still a mirror") {
    Shared w;
    const ClientId small = w.sit(1, {70, 16}), big = w.sit(2, {100, 30});
    w.from(big, proto::Input{"x"});
    w.from(small, proto::SetMode{true});
    CHECK(!w.m.clients.at(small).synced);
    w.prints(w.tab(big), filled(28) + std::string(90, 'w'));
    w.tick();
    CHECK(w.row(small, 15) == std::string(62, 'w'));  // (the line's end, where the cursor is: columns 30 on -- cut at its edge, not wrapped by it)
    CHECK(!w.row(small, 14).ends_with("ww"));
}
