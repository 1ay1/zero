// The server's program, headless (Server::update: no ptys, no sockets): what
// a client can send that a terminal never would -- a screen of 65535 x 65535,
// a click two billion cells away -- and what a terminal can do that the
// layout didn't plan for: more frames than rows.

#include <climits>
#include <string>
#include <vector>

#include "zero/server/server.hpp"
#include "zt.hpp"

using namespace zero;
using server::Server;

namespace {

constexpr std::int64_t kNow = 1'800'000'000'000;

struct World {
    Server::Model m;
    ClientId me{1};

    void from(proto::ClientMsg msg) { (void)Server::update(m, server::FromClient{me, std::move(msg), kNow}); }
    void tick() {
        (void)Server::update(m, server::Tick{});
        (void)Server::update(m, server::Push{});
    }
    explicit World(proto::Size size) {
        m.state_path = "/nonexistent/zero-test.state";  // (saves go to a writer that never runs here)
        (void)Server::update(m, server::Accepted{me, kNow});
        proto::Hello h;
        h.size = size;
        h.window = "w";
        h.cwd = "/tmp";
        from(h);
        tick();
    }
    const server::Tab& shown() const { return m.tabs.at(m.clients.at(me).tab); }
    /// Every shell prints: rows of text, a wide glyph and an accent in each (what a preview copies cell by cell).
    void print() {
        std::vector<TabId> ids;
        for (const auto& [id, _] : m.tabs) ids.push_back(id);
        std::string rows;
        for (int k = 0; k < 40; ++k) rows += "row " + std::to_string(k) + " 漢字 e\xcc\x81 " + std::string(200, 'x') + "\r\n";
        for (const TabId id : ids) (void)Server::update(m, server::PtyData{id, rows, kNow});
    }
    /// Everything that draws a tab: the menu's previews of every window, the list, a repaint.
    void draw_all() {
        print();
        from(proto::Watch{true, proto::kWatchAll});
        tick();
        from(proto::List{});
        from(proto::Redraw{});
        tick();
        from(proto::Watch{false, 0});
    }
};

}  // namespace

TEST("server: a terminal that only looks on and lags gets no pictures until it caught up; the one in use is left alone") {
    World w{{80, 24}};
    const ClientId other{2};
    (void)Server::update(w.m, server::Accepted{other, kNow});
    proto::Hello h;
    h.size = {40, 12};
    h.window = "w";
    (void)Server::update(w.m, server::FromClient{other, h, kNow + 1});
    (void)Server::update(w.m, server::FromClient{w.me, proto::Use{}, kNow + 2});
    (void)Server::update(w.m, server::FromClient{w.me, proto::Input{"x"}, kNow + 3});
    w.tick();
    auto& onlooker = w.m.clients.at(other);
    auto& in_use = w.m.clients.at(w.me);
    CHECK(in_use.synced && !onlooker.synced);
    (void)Server::update(w.m, server::ClientLag{other, true});
    w.print();
    w.tick();
    CHECK(onlooker.dirty);  // (owed, not queued behind what it hasn't taken)
    (void)Server::update(w.m, server::ClientLag{other, false});
    w.tick();
    CHECK(!onlooker.dirty);
    // the one in use lags: it stays in step (its shell waits for it, as ever)
    (void)Server::update(w.m, server::ClientLag{w.me, true, true});
    CHECK(in_use.synced);
    (void)Server::update(w.m, server::ClientLag{w.me, false});
    // of the tab's own size, and only looking on: it lags, mirrors, and is in step again after
    (void)Server::update(w.m, server::FromClient{other, proto::Resize{{80, 24}, 0}, kNow + 4});
    CHECK(onlooker.synced);
    (void)Server::update(w.m, server::ClientLag{other, true});
    CHECK(onlooker.synced);  // (a burst it hasn't read yet: nothing to it)
    (void)Server::update(w.m, server::ClientLag{other, true, true});
    CHECK(!onlooker.synced);
    w.print();
    (void)Server::update(w.m, server::ClientLag{other, false});
    CHECK(onlooker.synced);
    (void)Server::update(w.m, server::ClientGone{other});
    w.tick();
}

TEST("server: a program's clipboard is the terminal's in use; the answer goes back to the program, once, under its own id") {
    World w{{80, 24}};
    const ClientId other{2};
    (void)Server::update(w.m, server::Accepted{other, kNow});
    proto::Hello h;
    h.size = {80, 24};
    h.window = "w";
    (void)Server::update(w.m, server::FromClient{other, h, kNow + 1});
    (void)Server::update(w.m, server::FromClient{w.me, proto::Input{"x"}, kNow + 2});
    const TabId tab = w.m.clients.at(w.me).tab;
    (void)Server::update(w.m, server::PtyData{tab, "\x1b]5522;type=read:id=mine;aW1hZ2UvcG5n\x1b\\", kNow});
    CHECK(w.m.clip_asked.size() == 1 && w.m.clip_asked.begin()->second.client == w.me && w.m.clip_asked.begin()->second.id == "mine");
    const std::uint32_t id = w.m.clip_asked.begin()->first;
    (void)Server::update(w.m, server::FromClient{other, proto::ClipReply{id, "\x1b]5522;type=read:status=DONE\x1b\\"}, kNow});
    CHECK(w.m.clip_asked.size() == 1);  // (not the one that was asked: nobody's answer)
    w.from(proto::ClipReply{id, "\x1b]5522;type=read:status=OK:id=z1\x1b\\"});
    CHECK(w.m.clip_asked.size() == 1);  // (more follows)
    w.from(proto::ClipReply{id, "\x1b]5522;type=read:status=DONE:id=z1\x1b\\"});
    CHECK(w.m.clip_asked.empty());
    // the terminal goes before it answers: no question is left open
    (void)Server::update(w.m, server::PtyData{tab, "\x1b]52;c;?\x07", kNow});
    CHECK(w.m.clip_asked.size() == 1);
    (void)Server::update(w.m, server::ClientGone{w.me});
    CHECK(w.m.clip_asked.empty());
    // a program that never stops asking: a few at a time
    for (int k = 0; k < 100; ++k) (void)Server::update(w.m, server::PtyData{tab, "\x1b]52;c;?\x07", kNow});
    CHECK(w.m.clip_asked.size() <= 16);
}

TEST("server: a hello can't ask for a screen no terminal has") {
    World w({65535, 65535});
    CHECK(w.m.clients.at(w.me).size.cols <= 2000);
    CHECK(w.m.clients.at(w.me).size.rows <= 1000);
    CHECK(w.shown().size.cols <= 2000 && w.shown().size.rows <= 1000);
    w.from(proto::Split{true, {}});
    w.from(proto::Split{false, {}});
    w.draw_all();  // (W x H grids: 4 billion cells each, before)
    CHECK(w.shown().area.cols <= 2000 && w.shown().area.rows <= 1000);
}

TEST("server: nor can a resize, split or not") {
    World w({100, 30});
    w.from(proto::Resize{{65535, 65535}, 0});
    w.tick();
    CHECK(w.m.clients.at(w.me).size.cols <= 2000 && w.m.clients.at(w.me).size.rows <= 1000);
    w.from(proto::Split{true, {}});
    w.from(proto::Resize{{65535, 65535}, 0});
    w.draw_all();
    CHECK(w.shown().area.cols <= 2000 && w.shown().area.rows <= 1000);
    w.from(proto::Resize{{0, 0}, 0});
    w.from(proto::Resize{{1, 1}, 0});
    w.draw_all();
}

TEST("server: more frames than the terminal has rows, or columns, draws inside the tab") {
    for (const bool down : {true, false}) {
        World w({100, 30});
        for (int k = 0; k < 3; ++k) w.from(proto::Split{down, {}});
        w.tick();
        CHECK(w.shown().layout.size() == 7);  // (four frames, three splits)
        // the terminal shrinks under them: every frame keeps a row and a
        // column in the layout, and some of those are past the edge
        for (const proto::Size s : {proto::Size{100, 5}, proto::Size{5, 30}, proto::Size{3, 3}, proto::Size{2, 2}}) {
            w.from(proto::Resize{s, 0});
            w.draw_all();
            w.from(proto::ShowNumbers{true});
            w.from(proto::ShowNumbers{false});
            for (std::int8_t dir = 0; dir < 4; ++dir) w.from(proto::FocusFrame{dir, 0});
            for (std::uint8_t n = 1; n <= 4; ++n) {
                w.from(proto::FocusFrame{0, n});  // (a frame laid out past the edge has the keys)
                w.draw_all();
            }
            w.from(proto::ZoomFrame{});
            w.draw_all();
            w.from(proto::ZoomFrame{});
        }
        CHECK(w.m.tabs.contains(w.m.clients.at(w.me).tab));
    }
}

TEST("server: a click or a wheel anywhere at all") {
    World w({100, 30});
    w.from(proto::Split{true, {}});
    w.tick();
    for (const std::int32_t at : {INT_MIN, INT_MIN + 1, -1, 0, 1, 65536, INT_MAX - 1, INT_MAX}) {
        w.from(proto::FrameMouse{0, at, at, false, 1});
        w.from(proto::FrameMouse{32, at, 3, false, 1});  // (a drag)
        w.from(proto::FrameMouse{0, at, at, true, 1});
        w.from(proto::FrameMouse{64, 3, at, false, 0});
        w.from(proto::FrameWheel{at, at, at});
    }
    // ...and dragging a border as far as that
    w.from(proto::FrameMouse{0, 1, 15, false, 2});
    for (const std::int32_t at : {INT_MIN, INT_MAX, 0})
        w.from(proto::FrameMouse{32, 5, at, false, 2});
    w.from(proto::FrameMouse{0, 5, 5, true, 2});
    w.draw_all();
    CHECK(w.m.tabs.contains(w.m.clients.at(w.me).tab));
}

TEST("server: a save bigger than a frame on a socket may be still brings every tab back") {
    proto::Saved st;
    st.windows.emplace_back();
    st.windows[0].name = "big";
    for (int k = 0; k < 30; ++k) {  // 30 tabs, 3 MiB of output each: 90 MiB in one frame
        proto::SavedTab t;
        t.cwd = "/tmp";
        t.size = {100, 30};
        t.screen.assign(3u << 20, 'x');
        st.windows[0].tabs.push_back(std::move(t));
    }
    std::string bytes(proto::kSavedMagic, sizeof proto::kSavedMagic);
    const auto fp = wire::to_le(proto::kSavedFingerprint);
    bytes.append(reinterpret_cast<const char*>(&fp), sizeof fp);
    wire::append_frame(bytes, st);
    CHECK(bytes.size() > wire::kMaxFrame);
    bool unread = true;
    auto [back, cmd] = Server::restore(bytes, kNow, &unread);
    CHECK(!unread);
    CHECK(back.windows.size() == 1 && back.tabs.size() == 30);
}

TEST("server: a save that isn't one is said to be unread; one that is, isn't") {
    World w({100, 30});
    const std::string good = Server::save(w.m, kNow);
    bool unread = true;
    auto [back, c0] = Server::restore(good, kNow, &unread);
    CHECK(!unread && back.windows.size() == 1);
    {
        std::string bad = good;
        bad[9] = static_cast<char>(bad[9] ^ 0x5a);  // (another format's fingerprint)
        auto [none, c1] = Server::restore(bad, kNow, &unread);
        CHECK(unread && none.windows.empty());
    }
    {
        auto [none, c1] = Server::restore(std::string_view(good).substr(0, 40), kNow, &unread);  // (cut short)
        CHECK(unread && none.windows.empty());
    }
    {
        auto [none, c1] = Server::restore("not a save at all", kNow, &unread);
        CHECK(unread && none.windows.empty());
    }
    {
        auto [none, c1] = Server::restore({}, kNow, &unread);  // (no file: nothing to keep)
        CHECK(!unread && none.windows.empty());
    }
}
