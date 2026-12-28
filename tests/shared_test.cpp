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
        const auto& t = w.m.tabs.at(w.tab(big)).term()->screen;
        const int off = std::max(0, std::min(t.cursor().row.v - 15, t.size().rows - 16));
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
    w.prints(right, "text");
    w.tick(), w.tick();
    CHECK(draws(small).size() == 1 && w.seats.at(small).bytes < 600);
    CHECK(w.seats.at(small).term.screen.cursor().row.v == w.seats.at(big).term.screen.cursor().row.v);
    // past the terminal's right edge: not there; across it: cut
    w.prints(right, "\x1b_Ga=d,d=a\x1b\\\x1b[3;20H" + pic);
    w.tick(), w.tick();
    CHECK(draws(big).size() == 1 && draws(small).empty());
    w.prints(right, "\x1b_Ga=d,d=a\x1b\\\x1b[3;9H" + pic);  // (columns 58 to 60)
    w.tick(), w.tick();
    CHECK(draws(big).size() == 1 && draws(small).size() == 1);
    if (draws(small).size() == 1) CHECK(draws(small).front().col == 58 && draws(small).front().width <= 20);
    // the smaller one's view goes down with the cursor: the picture goes out at its top, and is back
    w.prints(right, "\x1b[30;1H");
    w.tick(), w.tick();
    CHECK(draws(small).empty() && draws(big).size() == 1);
    w.prints(right, "\x1b[1;1H");
    w.tick(), w.tick();
    CHECK(draws(small).size() == 1);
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

TEST("shared: a mirror that switches between inline and fullscreen is still a mirror") {
    Shared w;
    const ClientId small = w.sit(1, {70, 16}), big = w.sit(2, {100, 30});
    w.from(big, proto::Input{"x"});
    w.from(small, proto::SetMode{true});
    CHECK(!w.m.clients.at(small).synced);
    w.prints(w.tab(big), filled(28) + std::string(90, 'w'));
    w.tick();
    CHECK(w.row(small, 15) == "$ " + std::string(68, 'w'));  // (cut at its edge, not wrapped by it)
}
