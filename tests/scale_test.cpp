// zero doesn't slow down: not with many tabs, not with full scrollbacks, not
// after a long time. The server is pure (Server::update), so this drives the
// real program headlessly -- no ptys, no sockets -- and times each thing it
// does often: a keystroke, a shell's echo, output in a tab nobody watches,
// the window list going out, a save, a repaint tick, a tab switch. Each is
// timed with 1 tab and with 200 tabs whose histories are full, and again
// after a long run (thousands of tabs opened and closed, hours of output).
//
// What must hold: a keystroke and its echo cost the same however many tabs
// there are (O(1) in tabs); the rest stay under budgets that keep the server
// far from a frame (16 ms) even at 200 tabs; and a long run is no slower
// than a fresh one. Prints the numbers; fails on a breach.
//
// zero_scale [tabs]   (default 200)

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <functional>
#include <string>
#include <vector>

#include <toe/term/update.hpp>

#include "zero/server/server.hpp"
#include "zero/ui/inline.hpp"

using namespace zero;
using server::Server;
using clk = std::chrono::steady_clock;
/// This thread's own running time: a worst case by the wall clock is whatever
/// else the machine was doing for a turn of its scheduler.
double cpu_us() {
    timespec t{};
    ::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return static_cast<double>(t.tv_sec) * 1e6 + static_cast<double>(t.tv_nsec) / 1e3;
}

namespace {

int failures = 0;
#define EXPECT(cond, ...)                                                                \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            ++failures;                                                                  \
            std::fprintf(stderr, "  \x1b[31mFAIL\x1b[0m %s:%d: ", __FILE__, __LINE__); \
            std::fprintf(stderr, __VA_ARGS__);                                           \
            std::fprintf(stderr, "\n");                                                  \
        }                                                                                \
    } while (0)

std::int64_t now_ms = 1'800'000'000'000;

/// Median microseconds of `reps` runs of `f` (after a warm-up).
double us(int reps, const std::function<void()>& f) {
    f();
    std::vector<double> t;
    t.reserve(static_cast<std::size_t>(reps));
    for (int i = 0; i < reps; ++i) {
        const auto a = clk::now();
        f();
        t.push_back(std::chrono::duration<double, std::micro>(clk::now() - a).count());
    }
    std::ranges::sort(t);
    return t[t.size() / 2];
}

/// What a busy shell's history looks like: coloured build lines.
std::string lines(int n, int salt) {
    std::string s;
    char buf[200];
    for (int i = 0; i < n; ++i) {
        std::snprintf(buf, sizeof buf, "\x1b[32m[%6d]\x1b[0m compiling src/module_%d.cpp -> obj/%d.o \x1b[2m(%d ms)\x1b[0m\r\n", i + salt, i % 97,
                      i, i % 900);
        s += buf;
    }
    return s;
}

struct World {
    Server::Model m;
    ClientId me{1};
    std::vector<TabId> tabs;

    void from(proto::ClientMsg msg) { (void)Server::update(m, server::FromClient{me, std::move(msg), now_ms}); }

    explicit World(int ntabs, int history) {
        m.state_path = "/nonexistent/zero-scale.state";  // (saves go to a writer that never runs here)
        (void)Server::update(m, server::Accepted{me, now_ms});
        proto::Hello h;
        h.size = {120, 40};
        h.window = "w";
        h.cwd = "/tmp";
        from(h);
        for (int k = 1; k < ntabs; ++k) from(proto::NewTab{"/tmp", {}});
        for (const auto& [id, _] : m.tabs) tabs.push_back(id);
        // every tab's history full (the server keeps 10000 lines a tab)
        const std::string full = lines(history, 0) + "$ ";
        for (const TabId t : tabs) (void)Server::update(m, server::PtyData{t, full, now_ms});
        // and the shown one: its prompt
        (void)Server::update(m, server::Tick{});
        (void)Server::update(m, server::Push{});
    }
    TabId shown() const { return m.clients.at(me).tab; }
    TabId background() const { return tabs.front() == shown() ? tabs.back() : tabs.front(); }
};

struct Costs {
    double key, echo, bg_output, push, save, tick, switch_tab, list, close, activity, menu_activity, slice;
};

/// A save is the background's: the loop only hands it the state. (No
/// writer runs here: say it's done, as it would.)
void saved(Server::Model& m) { (void)Server::update(m, server::SaveDone{}); }

Costs measure(World& w) {
    Costs c{};
    const TabId fg = w.shown(), bg = w.background();
    // a keystroke: the client's Input to the shell
    c.key = us(400, [&] { w.from(proto::Input{"x"}); });
    // its echo: the shell writes the character back
    c.echo = us(400, [&] { (void)Server::update(w.m, server::PtyData{fg, "x", ++now_ms}); });
    // a line of output in a tab nobody watches
    c.bg_output = us(400, [&] { (void)Server::update(w.m, server::PtyData{bg, "building... done\r\n", ++now_ms}); });
    // the whole window list going out (the list itself changed: a tab opened, renamed...)
    c.push = us(40, [&] {
        w.m.dirty = true;
        (void)Server::update(w.m, server::Push{});
    });
    // activity in a tab out of sight going out: just that tab
    c.activity = us(200, [&] {
        (void)Server::update(w.m, server::PtyData{bg, "x\r\n", ++now_ms});
        (void)Server::update(w.m, server::Push{});
    });
    // ...with the menu open (live previews of the window it looks at)
    w.from(proto::Watch{true, 0});
    c.menu_activity = us(100, [&] {
        (void)Server::update(w.m, server::PtyData{bg, "x\r\n", ++now_ms});
        (void)Server::update(w.m, server::Push{});
    });
    w.from(proto::Watch{false, 0});
    // the list asked for (the menu)
    c.list = us(40, [&] { w.from(proto::List{}); });
    // a save after output everywhere (every tab changed): the loop's part
    c.save = us(20, [&] {
        w.m.layout_dirty = true;
        w.m.save_ticks = 100;
        (void)Server::update(w.m, server::SaveTick{});
        saved(w.m);
    });
    // a slice of painting saved output (every tab changed): the most a key waits for it
    double worst = 0;
    for (int k = 0; k < 5; ++k) {
        for (const TabId t : w.tabs) (void)Server::update(w.m, server::PtyData{t, "more\r\n", ++now_ms});
        while (!w.m.stale.empty()) {
            const double a = cpu_us();
            (void)Server::update(w.m, server::SaveSlice{});
            worst = std::max(worst, cpu_us() - a);
        }
    }
    c.slice = worst;
    // closing a tab (it's saved at once: a closed tab never comes back)
    c.close = us(10, [&] {
        w.from(proto::NewTab{"/tmp", {}});
        TabId made{};
        for (const auto& [id, _] : w.m.tabs) made = std::max(made, id);
        (void)Server::update(w.m, server::PtyClosed{made});
        saved(w.m);
    });
    // the 33 ms repaint tick, nothing owed
    c.tick = us(400, [&] { (void)Server::update(w.m, server::Tick{}); });
    // switching to another tab and back (each streams what this terminal hasn't seen)
    const auto it = std::ranges::find(w.tabs, fg);
    const TabId other = it + 1 != w.tabs.end() ? *(it + 1) : w.tabs.front();
    c.switch_tab = us(20, [&] {
        w.from(proto::SelectTab{other.v});
        (void)Server::update(w.m, server::PtyData{other, "$ ", ++now_ms});
        w.from(proto::SelectTab{fg.v});
        (void)Server::update(w.m, server::PtyData{fg, "$ ", ++now_ms});
    }) / 2;
    return c;
}

void print(const char* what, const Costs& c) {
    std::printf("  %-34s key %4.1f  echo %4.1f  bg %4.1f  activity %5.1f  menu-activity %6.1f  slice %6.1f  save %6.1f  close %6.1f  switch %5.1f  | whole list %6.1f  (µs)\n",
                what, c.key, c.echo, c.bg_output, c.activity, c.menu_activity, c.slice, c.save, c.close, c.switch_tab, c.push);
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (const char* p = std::getenv("ZERO_STATE")) {  // (debugging: does this saved state restore?)
        std::FILE* f = std::fopen(p, "rb");
        std::string bytes;
        char buf[65536];
        for (std::size_t n; f && (n = std::fread(buf, 1, sizeof buf, f)) > 0;) bytes.append(buf, n);
        if (f) std::fclose(f);
        auto [back, cmd] = Server::restore(bytes, now_ms);
        std::printf("%s: %zu bytes, restored %zu windows, %zu tabs\n", p, bytes.size(), back.windows.size(), back.tabs.size());
        return back.tabs.empty() ? 1 : 0;
    }
    const int many = argc > 1 ? std::max(2, std::atoi(argv[1])) : 200;
    const int kHistory = argc > 2 ? std::atoi(argv[2]) : 10'500;  // past the 10000 a tab keeps

    // A frame too small to share (a 6-column terminal split once, then its
    // 3-column frame split again) is refused, not laid outside its parent.
    {
        Server::Model m;
        const ClientId me{1};
        m.state_path = "/nonexistent/zero-scale.state";
        (void)Server::update(m, server::Accepted{me, now_ms});
        proto::Hello h;
        h.size = {6, 20};
        h.window = "w";
        h.cwd = "/tmp";
        (void)Server::update(m, server::FromClient{me, h, now_ms});
        const auto split = [&] { (void)Server::update(m, server::FromClient{me, proto::Split{false, {}}, now_ms}); };
        const auto nodes = [&] { return m.tabs.at(m.clients.at(me).tab).layout.size(); };
        split();
        const std::size_t once = nodes();
        split();
        EXPECT(once == 3, "a split of a 6-column tab made %zu layout nodes, not 3", once);
        EXPECT(nodes() == once, "a 3-column frame was split again (%zu nodes)", nodes());
    }

    // State from a zero that let frames share shells: one shell in two frames,
    // a frame showing another tab's shell, a frame's shell shown nowhere
    // (hidden). Read back, every frame runs its own shell, and nothing is lost:
    // the hidden one is a tab of its own.
    {
        proto::Saved old;
        auto& w = old.windows.emplace_back();
        w.name = "old";
        const auto tab = [](std::int32_t pane_of, std::string layout) {
            proto::SavedTab t;
            t.pane_of = pane_of;
            t.layout = std::move(layout);
            t.cwd = "/";
            t.size = {80, 24};
            return t;
        };
        w.tabs.push_back(tab(-1, "|50(#0,|50(#0,#1))"));  // #0 twice, and #1 (tab 2's own)
        w.tabs.push_back(tab(-1, ""));                     // tab 2
        w.tabs.push_back(tab(0, ""));                      // a frame of tab 1's, shown nowhere
        auto [back, cmd] = Server::from_saved(old, {}, now_ms);
        (void)cmd;
        std::size_t frames = 0, listed = 0;
        bool shared = false;
        for (const auto& [wid, win] : back.windows) listed += win.tabs.size();
        for (const auto& [id, t] : back.tabs) {
            if (t.layout.empty()) continue;
            std::vector<zero::TabId> seen;
            for (const auto& n : t.layout) {
                if (!n.buffer) continue;
                ++frames;
                const auto* b = back.tabs.contains(n.buffer) ? &back.tabs.at(n.buffer) : nullptr;
                shared = shared || !b || (b->id != t.id && b->split_of != t.id) || std::ranges::find(seen, n.buffer) != seen.end();
                seen.push_back(n.buffer);
            }
        }
        EXPECT(!shared, "an old saved state still shows a shell twice, or another tab's");
        EXPECT(back.tabs.size() == 3, "an old saved state lost or made shells: %zu, not 3", back.tabs.size());
        EXPECT(listed == 3, "the shell no frame showed isn't a tab of its own (%zu tabs listed)", listed);
        (void)frames;
    }

    std::printf("zero scale: each operation's cost, 1 tab vs %d tabs (histories full)\n", many);
    const auto t0 = clk::now();
    World one{2, kHistory};
    std::printf("  (1 tab made in %.0f ms)\n", std::chrono::duration<double, std::milli>(clk::now() - t0).count());
    const Costs c1 = measure(one);
    print("2 tabs", c1);
    World lots{many, kHistory};
    const Costs cn = measure(lots);
    char label[64];
    std::snprintf(label, sizeof label, "%d tabs", many);
    print(label, cn);

    // A long run: thousands of tabs opened and closed (their ids, their
    // marks, what each terminal remembers of them), hours of output.
    for (int round = 0; round < 3000; ++round) {
        lots.from(proto::NewTab{"/tmp", {}});
        TabId made{};
        for (const auto& [id, _] : lots.m.tabs) made = std::max(made, id);
        (void)Server::update(lots.m, server::PtyData{made, "a short-lived tab\r\n$ ", ++now_ms});
        (void)Server::update(lots.m, server::PtyClosed{made});
        if (round % 10 == 0) (void)Server::update(lots.m, server::PtyData{lots.background(), lines(50, round), ++now_ms});
    }
    lots.m.dirty = true;
    (void)Server::update(lots.m, server::Push{});
    const Costs cl = measure(lots);
    std::snprintf(label, sizeof label, "%d tabs, after 3000 more came+went", many);
    print(label, cl);
    std::size_t remembered = 0;
    for (const auto& [_, c] : lots.m.clients) remembered += c.shown.size() + c.frame_rows.size();
    std::printf("  tabs alive %zu · per-terminal memory of tabs %zu entries\n", lots.m.tabs.size(), remembered);

    // the history budget: re-capped a few tabs a tick, until all follow it
    for (int i = 0; i < 400; ++i) (void)Server::update(lots.m, server::Tick{});
    std::size_t history = 0;
    for (const auto& [_, t] : lots.m.tabs) history += static_cast<std::size_t>(t.term()->screen.history_rows());
    std::printf("  history kept, every tab together: %zu lines (%zu tabs, ~%zu MB)\n", history, lots.m.tabs.size(), history * 120 * 24 / (1 << 20));
    // the budget, or the floor each tab keeps when there are very many
    const std::size_t allowed = std::max<std::size_t>(200'000, lots.m.tabs.size() * 1'000) + 10'000;
    EXPECT(history <= allowed, "every tab together keeps %zu lines of history (allowed %zu)", history, allowed);

    // a save reads back whole: every tab, each with its output
    {
        while (!lots.m.stale.empty()) (void)Server::update(lots.m, server::SaveSlice{});
        const std::string bytes = Server::save(lots.m, now_ms);
        const auto r0 = clk::now();
        auto [back, cmd] = Server::restore(bytes, now_ms);
        const double restore_ms = std::chrono::duration<double, std::milli>(clk::now() - r0).count();
        std::printf("  restoring %zu tabs (after a crash or a reboot): %.0f ms\n", back.tabs.size(), restore_ms);
        EXPECT(restore_ms < 2000, "restoring %zu tabs takes %.0f ms (budget 2 s: a terminal waits for it)", back.tabs.size(), restore_ms);
        std::size_t with_output = 0;
        for (const auto& [_, t] : back.tabs) with_output += t.term()->screen.history_rows() > 0;
        EXPECT(back.tabs.size() == lots.m.tabs.size(), "a save read back has %zu tabs, not %zu", back.tabs.size(), lots.m.tabs.size());
        EXPECT(with_output == back.tabs.size(), "a save read back: %zu of %zu tabs have their output", with_output, back.tabs.size());
        std::printf("  a save: %.1f MB, reads back %zu tabs\n", static_cast<double>(bytes.size()) / (1 << 20), back.tabs.size());

        // each tab came back from its pack (toe's own cells), the same lines it had
        std::size_t from_pack = 0;
        for (const auto& [_, t] : back.tabs) from_pack += t.saved_pack.has_value();
        EXPECT(from_pack == back.tabs.size(), "%zu of %zu tabs came back from their pack", from_pack, back.tabs.size());
        const auto text = [](const toe::term::Model& m, std::int64_t abs) {
            std::string s;
            for (const auto& c : m.screen.abs_row_cells(abs)) s += c.cp < 0x80 ? static_cast<char>(c.cp) : '?';
            while (!s.empty() && s.back() == ' ') s.pop_back();
            return s;
        };
        for (const auto& [wid, w] : lots.m.windows) {
            const server::Window* bw = nullptr;
            for (const auto& [_, x] : back.windows) if (x.name == w.name) bw = &x;
            if (!bw || w.tabs.empty() || bw->tabs.empty()) continue;
            const auto& a = *lots.m.tabs.at(w.tabs.front()).term();
            const auto& b = *back.tabs.at(bw->tabs.front()).term();
            const std::int64_t ha = a.screen.history_rows(), hb = b.screen.history_rows();
            bool same = hb > 0;
            for (std::int64_t k = 1; same && k <= std::min<std::int64_t>(hb, 50); ++k) same = text(a, ha - k) == text(b, hb - k);
            EXPECT(same, "window %s came back with other lines than it had", w.name.c_str());
            break;  // (one is enough: they're all made alike)
        }

        // a file an older zero wrote (no packs): every tab from its screen
        const auto pk = bytes.find(std::string_view(proto::kPacksMagic, sizeof proto::kPacksMagic));
        EXPECT(pk != std::string::npos, "a save holds no packs");
        if (pk != std::string::npos) {
            for (const std::string_view b : {std::string_view(bytes).substr(0, pk), std::string_view(bytes).substr(0, bytes.size() - 7)}) {
                auto [old, c2] = Server::restore(b, now_ms);
                std::size_t shown = 0;
                for (const auto& [_, t] : old.tabs) shown += !text(*t.term(), t.term()->screen.history_rows()).empty() || t.term()->screen.history_rows() > 0;
                EXPECT(old.tabs.size() == lots.m.tabs.size() && shown == old.tabs.size(),
                       "a save without (whole) packs: %zu of %zu tabs back, %zu with their screen", old.tabs.size(), lots.m.tabs.size(), shown);
            }
        }
    }

    // ── the client: its bar, drawn after most output (it follows the output
    //    down): what it costs with a window of 1 tab and of `many` ──
    const auto bar_us = [&](int n) {
        proto::WindowInfo w;
        w.name = "work";
        for (int k = 0; k < n; ++k) {
            proto::TabInfo t;
            t.id = static_cast<std::uint32_t>(k + 1);
            t.label = "tab-" + std::to_string(k);
            t.program = k % 3 ? "fish" : "cargo";
            t.running = k % 3 == 0;
            w.tabs.push_back(std::move(t));
        }
        std::map<std::uint32_t, std::int64_t> seen, heard;
        for (int k = 0; k < n; ++k) heard[static_cast<std::uint32_t>(k + 1)] = now_ms;
        ui::BarView v;
        v.window = &w;
        v.current_tab = 1;
        v.seen = &seen;
        v.heard = &heard;
        v.now_ms = now_ms;
        return us(200, [&] { (void)ui::bar(v, 160); });
    };
    const double bar1 = bar_us(1), barn = bar_us(many);
    std::printf("  the bar (client): %.1f µs with 1 tab, %.1f µs with %d\n", bar1, barn, many);
    EXPECT(barn < 1500, "the bar takes %.0f µs to draw with %d tabs (budget 1.5 ms)", barn, many);

    // ── what must hold ──
    // Everything that happens per event -- a key, its echo, output anywhere,
    // that activity reaching each terminal (menu open or not), a save, a
    // tab closing, a switch -- costs the same with 1 tab or `many`, fresh or
    // after a long run: O(1) in tabs (2x + slack for timer noise).
    const auto flat = [](double one, double n) { return n <= std::max(one * 2.0, one + 15.0); };
    const auto all_flat = [&](const Costs& a, const Costs& b, const char* when) {
        EXPECT(flat(a.key, b.key), "%s: a keystroke costs %.1f µs, then %.1f µs", when, a.key, b.key);
        EXPECT(flat(a.echo, b.echo), "%s: an echo costs %.1f µs, then %.1f µs", when, a.echo, b.echo);
        EXPECT(flat(a.bg_output, b.bg_output), "%s: output out of sight costs %.1f µs, then %.1f µs", when, a.bg_output, b.bg_output);
        EXPECT(flat(a.activity, b.activity), "%s: activity reaching the terminals costs %.1f µs, then %.1f µs", when, a.activity, b.activity);
        EXPECT(flat(a.menu_activity, b.menu_activity), "%s: activity with the menu open costs %.1f µs, then %.1f µs", when, a.menu_activity, b.menu_activity);
        EXPECT(flat(a.tick, b.tick), "%s: the repaint tick costs %.1f µs, then %.1f µs", when, a.tick, b.tick);
        EXPECT(flat(a.switch_tab, b.switch_tab), "%s: a tab switch costs %.1f µs, then %.1f µs", when, a.switch_tab, b.switch_tab);
    };
    all_flat(c1, cn, "1 tab vs many");
    all_flat(cn, cl, "fresh vs after a long run");
    // a save and a close hand the state to the background: no painting, no
    // writing on the loop -- what's left is collecting the layout (a few µs a tab)
    EXPECT(cn.save < 1500 && cl.save < 1500, "a save holds the loop %.0f µs at %d tabs (budget 1.5 ms)", std::max(cn.save, cl.save), many);
    EXPECT(cn.close < 1500 && cl.close < 1500, "a tab closing holds the loop %.0f µs at %d tabs (budget 1.5 ms)", std::max(cn.close, cl.close), many);
    // painting saved output is sliced: a key waits for one slice at most
    EXPECT(cn.slice < 2500 && cl.slice < 2500, "a slice of save painting holds the loop %.0f µs (budget ~1 ms + one tab)", std::max(cn.slice, cl.slice));
    // the whole list is sent only when the list itself changes (a tab opened, renamed, closed)
    EXPECT(cn.push < 4000, "the whole window list takes %.0f µs at %d tabs (budget 4 ms)", cn.push, many);
    EXPECT(remembered <= lots.m.tabs.size() + 8, "terminals remember %zu closed tabs (only %zu are alive)", remembered, lots.m.tabs.size());

    std::printf("%s\n", failures ? "\x1b[31mFAILED\x1b[0m" : "\x1b[32mzero stays fast\x1b[0m");
    return failures ? 1 : 0;
}
