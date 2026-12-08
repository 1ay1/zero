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
#include <functional>
#include <string>
#include <vector>

#include <toe/term/update.hpp>

#include "zero/server/server.hpp"
#include "zero/ui/inline.hpp"

using namespace zero;
using server::Server;
using clk = std::chrono::steady_clock;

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
    double key, echo, bg_output, push, save, tick, switch_tab, list, close;
};

Costs measure(World& w) {
    Costs c{};
    const TabId fg = w.shown(), bg = w.background();
    // a keystroke: the client's Input to the shell
    c.key = us(400, [&] { w.from(proto::Input{"x"}); });
    // its echo: the shell writes the character back
    c.echo = us(400, [&] { (void)Server::update(w.m, server::PtyData{fg, "x", ++now_ms}); });
    // a line of output in a tab nobody watches
    c.bg_output = us(400, [&] { (void)Server::update(w.m, server::PtyData{bg, "building... done\r\n", ++now_ms}); });
    // the window list going out (every 200 ms while things change)
    c.push = us(40, [&] {
        w.m.dirty = true;
        (void)Server::update(w.m, server::Push{});
    });
    // the list asked for (the menu)
    c.list = us(40, [&] { w.from(proto::List{}); });
    // a save after output everywhere: every tab changed (the worst case)
    c.save = us(10, [&] {
        for (const TabId t : w.tabs) (void)Server::update(w.m, server::PtyData{t, "more\r\n", ++now_ms});
        w.m.layout_dirty = true;
        (void)Server::update(w.m, server::SaveTick{});
    }) - us(10, [&] {
        for (const TabId t : w.tabs) (void)Server::update(w.m, server::PtyData{t, "more\r\n", ++now_ms});
    });
    // closing a tab (it's saved at once: a closed tab never comes back)
    c.close = us(10, [&] {
        w.from(proto::NewTab{"/tmp", {}});
        TabId made{};
        for (const auto& [id, _] : w.m.tabs) made = std::max(made, id);
        (void)Server::update(w.m, server::PtyClosed{made});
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
    std::printf("  %-34s key %5.1f  echo %5.1f  bg-out %5.1f  push %7.1f  list %7.1f  save %8.1f  close %8.1f  tick %5.1f  switch %7.1f  (µs)\n",
                what, c.key, c.echo, c.bg_output, c.push, c.list, c.save, c.close, c.tick, c.switch_tab);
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

    std::printf("zero scale: each operation's cost, 1 tab vs %d tabs (histories full)\n", many);
    const auto t0 = clk::now();
    World one{1, kHistory};
    std::printf("  (1 tab made in %.0f ms)\n", std::chrono::duration<double, std::milli>(clk::now() - t0).count());
    const Costs c1 = measure(one);
    print("1 tab", c1);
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
    for (const auto& [_, c] : lots.m.clients) remembered += c.shown.size() + c.pane_rows.size();
    std::printf("  tabs alive %zu · per-terminal memory of tabs %zu entries\n", lots.m.tabs.size(), remembered);

    // the history budget: re-capped a few tabs a tick, until all follow it
    for (int i = 0; i < 400; ++i) (void)Server::update(lots.m, server::Tick{});
    std::size_t history = 0;
    for (const auto& [_, t] : lots.m.tabs) history += static_cast<std::size_t>(t.term->screen.history_rows());
    std::printf("  history kept, every tab together: %zu lines (%zu tabs, ~%zu MB)\n", history, lots.m.tabs.size(), history * 120 * 24 / (1 << 20));
    // the budget, or the floor each tab keeps when there are very many
    const std::size_t allowed = std::max<std::size_t>(200'000, lots.m.tabs.size() * 1'000) + 10'000;
    EXPECT(history <= allowed, "every tab together keeps %zu lines of history (allowed %zu)", history, allowed);

    // a save reads back whole: every tab, each with its output
    {
        for (int i = 0; i < 50; ++i) {
            lots.m.layout_dirty = true;
            (void)Server::update(lots.m, server::SaveTick{});
            (void)Server::update(lots.m, server::SaveTick{});
        }
        const std::string bytes = Server::save(lots.m, now_ms);
        const auto r0 = clk::now();
        auto [back, cmd] = Server::restore(bytes, now_ms);
        const double restore_ms = std::chrono::duration<double, std::milli>(clk::now() - r0).count();
        std::printf("  restoring %zu tabs (after a crash or a reboot): %.0f ms\n", back.tabs.size(), restore_ms);
        {
            const auto s0 = clk::now();
            back.layout_dirty = true;
            (void)Server::update(back, server::SaveTick{});
            const double first_save = std::chrono::duration<double, std::milli>(clk::now() - s0).count();
            std::printf("  its first save: %.1f ms\n", first_save);
            EXPECT(first_save < 10, "the first save after a restore takes %.1f ms", first_save);
        }
        EXPECT(restore_ms < 2000, "restoring %zu tabs takes %.0f ms (budget 2 s: a terminal waits for it)", back.tabs.size(), restore_ms);
        std::size_t with_output = 0;
        for (const auto& [_, t] : back.tabs) with_output += t.term->screen.history_rows() > 0;
        EXPECT(back.tabs.size() == lots.m.tabs.size(), "a save read back has %zu tabs, not %zu", back.tabs.size(), lots.m.tabs.size());
        EXPECT(with_output == back.tabs.size(), "a save read back: %zu of %zu tabs have their output", with_output, back.tabs.size());
        std::printf("  a save: %.1f MB, reads back %zu tabs\n", static_cast<double>(bytes.size()) / (1 << 20), back.tabs.size());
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
    // keystroke and echo: independent of how many tabs there are (2x + slack for noise)
    const auto flat = [](double one, double n) { return n <= std::max(one * 2.0, one + 15.0); };
    EXPECT(flat(c1.key, cn.key), "a keystroke costs %.1f µs with 1 tab, %.1f µs with %d", c1.key, cn.key, many);
    EXPECT(flat(c1.echo, cn.echo), "an echo costs %.1f µs with 1 tab, %.1f µs with %d", c1.echo, cn.echo, many);
    EXPECT(flat(c1.bg_output, cn.bg_output), "background output costs %.1f µs with 1 tab, %.1f µs with %d", c1.bg_output, cn.bg_output, many);
    EXPECT(flat(c1.tick, cn.tick), "the repaint tick costs %.1f µs with 1 tab, %.1f µs with %d", c1.tick, cn.tick, many);
    EXPECT(flat(c1.switch_tab, cn.switch_tab), "a tab switch costs %.1f µs with 1 tab, %.1f µs with %d", c1.switch_tab, cn.switch_tab, many);
    // the list and saves grow with tabs (they're about every tab) but stay far from a frame
    EXPECT(cn.push < 4000, "the window list takes %.0f µs at %d tabs (budget 4 ms)", cn.push, many);
    EXPECT(cn.list < 4000, "listing takes %.0f µs at %d tabs (budget 4 ms)", cn.list, many);
    EXPECT(cn.save < 8000, "a save takes %.0f µs at %d tabs (budget 8 ms)", cn.save, many);
    EXPECT(cn.close < 8000, "closing a tab takes %.0f µs at %d tabs (budget 8 ms)", cn.close, many);
    // a long run is no slower than a fresh one
    EXPECT(flat(cn.key, cl.key) && flat(cn.echo, cl.echo) && flat(cn.push, cl.push) && flat(cn.switch_tab, cl.switch_tab) && cl.save < 8000,
           "after a long run things got slower (see the numbers)");
    EXPECT(remembered <= lots.m.tabs.size() + 8, "terminals remember %zu closed tabs (only %zu are alive)", remembered, lots.m.tabs.size());

    std::printf("%s\n", failures ? "\x1b[31mFAILED\x1b[0m" : "\x1b[32mzero stays fast\x1b[0m");
    return failures ? 1 : 0;
}
