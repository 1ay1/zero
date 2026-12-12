// The menu staged and zoomed: a tab across the whole window, a window's tabs
// as cards, and fullscreen scrolling through a tab's history.

#include "view_common.hpp"

namespace zero::ui {
using namespace detail;

// ── the stage ─────────────────────────────────────────────────────────────
//
// Staged, the menu shows the tab you're on in the list the way it really
// is: its screen across the whole window, real size, in its own colours on
// the terminal's. The list floats over the bottom as a card with a shadow,
// and a shared pill at the top says what you're looking at. Zoom keeps that
// same menu card while giving the screen the full window.

CardRect stage_card(int width, int height, int items, bool compact, bool full_width) {
    CardRect r;
    r.w = full_width ? width : std::min(width, std::clamp(width * 7 / 10, 72, 100));
    const int want = items + 1 + 3;  // its rows, the "new window" row, borders and buttons
    // as tall as it needs, up to 60% of the window (35% while a window's cards show above it)
    const int cap = compact && height >= 20 ? height * 35 / 100 : height * 60 / 100;
    r.h = std::min(height - 1, std::clamp(want, 7, std::max(7, cap)));
    r.x = (width - r.w) / 2;
    r.y = std::max(0, height - r.h - 1);  // a row of the stage under it, for the shadow
    return r;
}

namespace detail {

/// A tab's screen as it is: row 0 at the top (cropped around the cursor
/// when it's taller than the stage), the terminal's default colours left as
/// its own, the cursor where the program has it.
void paint_screen(Canvas& cv, const proto::ScreenShot& shot, int W, int H) {
    constexpr std::uint32_t D = proto::kDefaultColor;
    for (int y = 0; y < H; ++y) cv.fill(0, y, W, Style{D, D});
    const int cols = shot.cols ? shot.cols : W;
    if (cols < W)  // the tab is narrower than this window: what's past its edge is nothing
        for (int y = 0; y < H; ++y) {
            cv.fill(cols, y, W - cols, Style{c::surface0, c::crust});
            cv.text(cols, y, "▏", Style{c::surface0, c::crust});
        }
    const int R = static_cast<int>(shot.rows.size());
    int top = 0;
    if (R > H) top = shot.cursor ? std::clamp(static_cast<int>(shot.cursor_row) - H * 2 / 3, 0, R - H) : R - H;
    int left = 0;
    if (cols > W && shot.cursor && shot.cursor_col >= W - 2) left = std::min(static_cast<int>(shot.cursor_col) - W * 2 / 3, cols - W);
    left = std::max(left, 0);
    for (int r = 0; r < std::min(H, R - top); ++r) {
        int col = 0;
        for (const auto& run : shot.rows[static_cast<std::size_t>(top + r)]) {
            std::uint32_t fg = run.fg, bg = run.bg;
            if (run.attr & proto::run_reverse) {
                std::swap(fg, bg);
                if (fg == D) fg = c::base;
                if (bg == D) bg = c::text;
            }
            if (run.attr & proto::run_dim) fg = blend(fg == D ? c::text : fg, bg == D ? c::base : bg, 0.45f);
            const Style st{fg, bg, (run.attr & proto::run_bold) != 0, false, (run.attr & proto::run_italic) != 0,
                           (run.attr & proto::run_underline) != 0};
            for (std::size_t i = 0; i < run.text.size();) {
                char32_t cp;
                const std::size_t len = next_cp(run.text, i, cp);
                const int cw = std::max(1, text_width(run.text.substr(i, len)));
                i += len;
                const int x = col - left;
                col += cw;
                if (x >= 0 && x + cw <= std::min(W, cols)) cv.put(x, r, cp, cw, st);
            }
        }
    }
    if (shot.cursor) {
        const int cy = static_cast<int>(shot.cursor_row) - top, cx = static_cast<int>(shot.cursor_col) - left;
        if (cy >= 0 && cy < H && cx >= 0 && cx < W) {
            const char32_t under = cv.cp_at(cx, cy);
            cv.put(cx, cy, under ? under : U' ', 1, Style{c::crust, acc, false});
        }
    }
}

}  // namespace detail
namespace {

/// A box with a rounded border, for what has no screen to show.
void box(Canvas& cv, int x, int y, int w, int h) {
    for (int r = y; r < y + h; ++r) cv.fill(x, r, w, Style{c::text, c::base});
    const Style b{c::surface2, c::base};
    for (int k = x + 1; k < x + w - 1; ++k) {
        cv.text(k, y, "─", b);
        cv.text(k, y + h - 1, "─", b);
    }
    for (int r = y + 1; r < y + h - 1; ++r) {
        cv.text(x, r, "│", b);
        cv.text(x + w - 1, r, "│", b);
    }
    cv.text(x, y, "╭", b);
    cv.text(x + w - 1, y, "╮", b);
    cv.text(x, y + h - 1, "╰", b);
    cv.text(x + w - 1, y + h - 1, "╯", b);
}

}  // namespace

// ── zoomed ─────────────────────────────────────────────────────────────────────
//
//      ⚡ 2/5  work › api  ◌ cargo build 42s  ● live  120×40     (the header pill)
//  ‹                                                          ›   (handles)
//          the tab, across the whole window, at its real size
//        work  1 zero   2 api ◌   3 logs │ far  1 db │ ↵ open  esc back   (the dock)
//
// Always the whole window, whatever the menu was: you're looking at a tab,
// not a thumbnail of one. The dock along the bottom is every tab of every
// window; hovering a chip peeks at it, a click flips to it, ↵ goes there.

namespace {

// ── zoomed on a window ──────────────────────────────────────────────────────────────
//
//               ⚡ work · 3 tabs · ● 1 live  ‹ 1/2 ›            (the header pill)
//   ╭ 1 zero ───────────── ✓ ╮  ╭ 2 api ───────── ◌ cargo ╮
//   │ $ make                    │  │    Compiling api …          │   (every tab, big: the
//   │ $ █                       │  │    Building [===>      ]   │    one the keys are on
//   ╰ ~/…/zero              now ╯  ╰ ~/…/api           ● live ╯    lifted, in the accent)
//        ←→↑↓ move  ⌃Z closer  ↵ open  ⇥ next window  esc back       (the hints)
//
// The window's exposé, across the whole window: the arrow keys walk the
// cards the way they're laid out, Ctrl+Z looks closer at one (the tab,
// full size; esc comes back here), ↵ opens it.

Canvas window_zoomed(const PanelView& v, int W, int H) {
    acc = v.accent;
    acc2 = v.accent2;
    static const proto::Windows empty;
    static const std::vector<Machine> no_machines;
    const proto::Windows& ws = v.windows ? *v.windows : empty;
    const auto& machines = v.machines ? *v.machines : no_machines;
    const std::vector<Item> items = panel_items(ws, machines, v.pick_buffers ? v.current_window : 0);
    Canvas cv(W, H, Style{c::text, c::crust});
    cv.hit_rect(0, 0, W, H, Target{Hit::list, -1});
    const int wi = v.zoom_window;
    if (wi < 0 || wi >= static_cast<int>(ws.list.size())) return cv;
    const auto& w = ws.list[static_cast<std::size_t>(wi)];
    std::vector<int> item_of(w.tabs.size(), -1);
    for (int i = 0; i < static_cast<int>(items.size()); ++i)
        if (items[static_cast<std::size_t>(i)].window == wi && items[static_cast<std::size_t>(i)].is_tab() &&
            items[static_cast<std::size_t>(i)].machine < 0)
            item_of[static_cast<std::size_t>(items[static_cast<std::size_t>(i)].tab)] = i;

    // the cards
    const GridArea a = zoom_grid_area(W, H);
    const int focus = v.hover.hit == Hit::card ? v.hover.index : v.selected;
    tab_grid(cv, w, item_of, a.x, a.y, a.w, a.h, v.hover, v.now_ms, w.id == v.current_window, v.current_tab, v.here, focus);

    // the header pill: the window, how many tabs, what's going on; which window of how many
    {
        int busy = 0, live = 0, pos = 0, nwin = 0;
        for (const auto& t : w.tabs) {
            busy += t.running || !is_shell(t.program);
            live += v.now_ms - t.active_ms < 2000;
        }
        for (std::size_t k = 0; k < ws.list.size(); ++k) {
            if (static_cast<int>(k) == wi) pos = nwin;
            ++nwin;
        }
        std::string info = " " + std::to_string(w.tabs.size()) + (w.tabs.size() == 1 ? " tab" : " tabs");
        if (busy) info += " · " + std::to_string(busy) + " busy";
        if (live) info += " · ● " + std::to_string(live) + " live";
        info += w.id == v.current_window ? " · this window " : w.clients ? " · open elsewhere " : " ";
        const std::string name = " ⚡ " + fit(w.name, 24) + " ";
        const std::string where = nwin > 1 ? " ‹ " + std::to_string(pos + 1) + "/" + std::to_string(nwin) + " › " : "";
        const int pw = text_width(name) + text_width(info) + text_width(where);
        int x = std::max(0, (W - pw) / 2);
        const int x0 = x;
        x = cv.text(x, 1, name, Style{c::crust, acc, true});
        cv.tint_bg(x0, 1, text_width(name), acc, acc2);
        x = cv.text(x, 1, info, Style{c::subtext1, c::surface0});
        if (!where.empty()) cv.text(x, 1, where, Style{c::overlay1, c::mantle, true});
        cv.shade(x0 + 1, 2, std::min(pw, W - x0 - 1), 1, c::crust, 0.4f);
    }
    // the hints, bottom centre
    if (H >= 6) {
        const std::string hint = W >= 78 ? " ←→↑↓ move   ⌃Z closer   ↵ open   ⇥ next window   esc back "
                                         : " ←→↑↓  ⌃Z closer  ↵ open  esc ";
        const int hw = text_width(hint);
        const int x = std::max(0, (W - hw) / 2);
        cv.text(x, H - 2, hint, Style{c::overlay1, c::surface0}, {}, W);
        cv.shade(x + 1, H - 1, std::min(hw, W - x - 1), 1, c::crust, 0.45f);
    }
    return cv;
}

}  // namespace

Canvas detail::zoomed(const PanelView& v, int W, int H) {
    if (v.zoom_window >= 0) return window_zoomed(v, W, H);
    return staged(v, W, H);
}

// ── a window's tabs, all at once ─────────────────────────────────────────────────
//
//   ╭ 1 zero ──────── ✓ ╮  ╭ 2 api ──── ◌ cargo ╮  ╭ 3 logs ─────── ╮
//   │ $ make           │  │    Compiling api …   │  │ GET /health 200    │
//   │ $ █              │  │    Building [===> ]  │  │ GET /users  200    │
//   ╰ ~/…/zero     now ╯  ╰ ~/…/api   ● live ╯  ╰ /var/log      2m ╯
//
// Selecting a window in the menu shows every tab of it like this (an
// exposé): each card the tab's real screen, live, cropped to where things
// happen (around its cursor); the tab the window shows ringed in the
// accent, the one under the mouse lifted and brightened. A click on a card
// opens that tab.

GridShape grid_shape(int total, int W, int H) {
    GridShape g;
    if (total <= 0) return g;
    constexpr int kMinW = 22, kMinH = 5;  // smaller and a card can't be read: show fewer, and say how many more
    // how many cards fit at a readable size
    int room = 0;
    for (int k = 1; k <= total; ++k) {
        const int cwk = (W - (k - 1) * 2) / k;
        if (cwk < kMinW) break;
        const int rmax = (H + 1) / (kMinH + 1);
        room = std::max(room, std::min(total, k * std::max(rmax, 0)));
    }
    room = std::max(room, 1);
    g.overflow = room < total;
    g.slots = g.overflow ? std::max(1, room - 1) : total;  // (the last slot: "+N more")
    const int n = g.slots + (g.overflow ? 1 : 0);
    // the layout whose cards show the most of a screen: each card a scaled-down
    // window (the tabs are about this area's shape), not a wide sliver
    double best = -1;
    long best_area = -1;
    for (int k = 1; k <= n; ++k) {
        const int rws = (n + k - 1) / k;
        const int cw = (W - (k - 1) * 2) / k, ch = std::min((H - (rws - 1)) / rws, cw / 2 + 3);
        if (cw < kMinW || ch < kMinH) continue;
        const double fit = std::min(static_cast<double>(cw) / W, static_cast<double>(ch) / std::max(H, 1));
        const long area = static_cast<long>(cw) * ch;
        if (fit > best + 1e-9 || (fit > best - 1e-9 && area > best_area)) best = fit, best_area = area, g.cols = k;
    }
    if (best < 0) g.cols = std::max(1, std::min(n, W / (kMinW + 2)));
    return g;
}

GridArea zoom_grid_area(int W, int H) { return {3, 3, std::max(1, W - 6), std::max(1, H - 7)}; }

namespace detail {

/// Every tab of window `w` as a card in a grid filling (x0, y0, W, H).
/// `items` maps each card to its menu item (a click there opens it);
/// `focus_item`, if any, is the card the keyboard is on (lifted, kept in view).
void tab_grid(Canvas& cv, const proto::WindowInfo& w, const std::vector<int>& item_of, int x0, int y0, int W, int H,
              const Target& hover, std::int64_t now_ms, bool own, std::uint32_t own_tab, const proto::ScreenShot* here,
              int focus_item) {
    const int total = static_cast<int>(w.tabs.size());
    if (total == 0 || W < 12 || H < 4) return;
    const GridShape g = grid_shape(total, W, H);
    // which tabs get a card: all of them, or (too many) a run of them around the focused / shown / hovered one
    std::vector<int> picks;
    const bool overflow = g.overflow;
    const int slots = g.slots;
    {
        int focus = 0;
        for (int i = 0; i < total; ++i)
            if (w.tabs[static_cast<std::size_t>(i)].id == w.active) focus = i;
        for (int i = 0; i < total; ++i)
            if (item_of[static_cast<std::size_t>(i)] == focus_item) focus = i;
        for (int i = 0; focus_item < 0 && i < total; ++i)
            if (hover.hit == Hit::card && item_of[static_cast<std::size_t>(i)] == hover.index) focus = i;
        const int start = std::clamp(focus - slots / 2, 0, std::max(0, total - slots));
        for (int i = start; i < start + slots && i < total; ++i) picks.push_back(i);
    }
    const int n = static_cast<int>(picks.size()) + (overflow ? 1 : 0);
    const int cols = std::min(g.cols, std::max(1, n));
    const int rws = (n + cols - 1) / cols;
    const int cw = (W - (cols - 1) * 2) / cols, ch = std::min((H - (rws - 1)) / rws, cw / 2 + 3);
    const int gw = cols * cw + (cols - 1) * 2, gh = rws * ch + (rws - 1);
    const int gx = x0 + (W - gw) / 2, gy = y0 + std::max(0, (H - gh) / 2);
    for (int slot = 0; slot < n; ++slot) {
        const int row = slot / cols, col = slot % cols;
        const int in_row = row == rws - 1 ? n - row * cols : cols;  // the last row, centred
        const int rx = gx + (cols - in_row) * (cw + 2) / 2;
        const int x = rx + col * (cw + 2), y = gy + row * (ch + 1);
        if (slot == static_cast<int>(picks.size())) {  // "+N more": the rest, by name
            const Style b{c::surface2, c::base};
            for (int r = y; r < y + ch; ++r) cv.fill(x, r, cw, Style{c::subtext0, c::base});
            for (int k = x + 1; k < x + cw - 1; ++k) cv.text(k, y, "╌", b), cv.text(k, y + ch - 1, "╌", b);
            for (int r = y + 1; r < y + ch - 1; ++r) cv.text(x, r, "╎", b), cv.text(x + cw - 1, r, "╎", b);
            const int more = total - static_cast<int>(picks.size());
            cv.text(x + 2, y + 1, "+" + std::to_string(more) + " more", Style{c::text, c::base, true});
            int yy = y + 2;
            for (int i = 0; i < total && yy < y + ch - 1; ++i) {
                if (std::ranges::find(picks, i) != picks.end()) continue;
                cv.text(x + 2, yy++, std::to_string(i + 1) + " " + fit(w.tabs[static_cast<std::size_t>(i)].label, cw - 6),
                        Style{c::overlay1, c::base}, Target{Hit::card, item_of[static_cast<std::size_t>(i)]}, x + cw - 1);
            }
            continue;
        }
        const int i = picks[static_cast<std::size_t>(slot)];
        const auto& t = w.tabs[static_cast<std::size_t>(i)];
        const Target tt{Hit::card, item_of[static_cast<std::size_t>(i)]};
        const bool lifted = hover == tt || (focus_item >= 0 && tt.index == focus_item), shown = t.id == w.active;
        const std::uint32_t edge = lifted ? acc : shown ? blend(acc, c::surface2, 0.35f) : c::surface1;
        // the card: a shadow, its frame, the screen inside
        cv.shade(x + 1, y + ch, cw, 1, c::crust, lifted ? 0.6f : 0.35f);
        cv.shade(x + cw, y + 1, 1, ch, c::crust, lifted ? 0.6f : 0.35f);
        for (int r = y; r < y + ch; ++r) cv.fill(x, r, cw, Style{c::text, c::mantle}, tt);
        const proto::ScreenShot& shot = t.screen.rows.empty() && own && t.id == own_tab && here ? *here : t.screen;
        if (!shot.rows.empty() && cw > 2 && ch > 2) {  // its real screen: the last lines that say something, to the cursor
            proto::ScreenShot tail = shot;
            int last = shot.cursor ? static_cast<int>(shot.cursor_row) : -1;
            for (int k = static_cast<int>(shot.rows.size()) - 1; k > last; --k) {
                bool any = false;
                for (const auto& run : shot.rows[static_cast<std::size_t>(k)])
                    if (run.text.find_first_not_of(' ') != std::string::npos || run.bg != proto::kDefaultColor) any = true;
                if (any) last = k;
            }
            const int first = std::max(0, last + 1 - (ch - 2));
            tail.rows.assign(shot.rows.begin() + first, shot.rows.begin() + std::max(first, last + 1));
            tail.cursor_row = static_cast<std::uint16_t>(std::max(0, static_cast<int>(shot.cursor_row) - first));
            tail.cursor = shot.cursor && static_cast<int>(shot.cursor_row) >= first;
            Canvas inner(cw - 2, ch - 2, Style{proto::kDefaultColor, proto::kDefaultColor});
            paint_screen(inner, tail, cw - 2, ch - 2);
            if (!lifted) inner.shade(0, 0, cw - 2, ch - 2, c::crust, shown ? 0.12f : 0.3f);
            cv.blit(inner, x + 1, y + 1);
        } else {
            cv.text(x + (cw - 3) / 2, y + ch / 2, "…", Style{c::overlay0, c::mantle});
        }
        const Style b{edge, c::mantle, lifted || shown};
        for (int k = x + 1; k < x + cw - 1; ++k) cv.text(k, y, "─", b), cv.text(k, y + ch - 1, "─", b);
        for (int r = y + 1; r < y + ch - 1; ++r) cv.text(x, r, "│", b), cv.text(x + cw - 1, r, "│", b);
        cv.text(x, y, "╭", b), cv.text(x + cw - 1, y, "╮", b), cv.text(x, y + ch - 1, "╰", b), cv.text(x + cw - 1, y + ch - 1, "╯", b);
        // title strip on the top edge: number, name, and what it's doing on the right
        const Status st = status_of(t);
        const std::string num = " " + std::to_string(i + 1) + " ";
        int tx = cv.text(x + 2, y, num, Style{lifted || shown ? c::crust : c::subtext0, lifted || shown ? acc : c::surface0, true});
        if (lifted || shown) cv.tint_bg(x + 2, y, text_width(num), acc, acc2);
        const std::string right = st.glyph == "›" ? std::string{} : " " + st.glyph + " " + fit(st.text, std::max(0, cw / 3)) + " ";
        const int rw = text_width(right);
        tx = cv.text(tx, y, " " + fit(t.label, std::max(1, cw - 8 - rw)) + " ", Style{shown ? c::text : c::subtext1, c::mantle, shown});
        if (!right.empty() && x + cw - 2 - rw > tx) cv.text(x + cw - 2 - rw, y, right, Style{st.fg, c::mantle});
        // footer on the bottom edge: its folder, and when it last spoke (or ● live)
        const bool live = now_ms - t.active_ms < 2000;
        const std::string age = live ? " ● live " : " " + ago(t.active_ms, now_ms) + " ";
        const int aw = text_width(age);
        cv.text(x + 2, y + ch - 1, " " + fit_path(pretty_cwd(t.cwd), std::max(1, cw - 7 - aw)) + " ", Style{c::blue, c::mantle});
        cv.text(x + cw - 2 - aw, y + ch - 1, age, Style{live ? c::green : c::overlay0, c::mantle});
        cv.hit_rect(x, y, cw, ch, tt);
    }
}

}  // namespace detail

Canvas staged(const PanelView& v, int W, int H) {
    acc = v.accent;
    acc2 = v.accent2;
    static const proto::Windows empty;
    static const std::vector<Machine> no_machines;
    static const std::vector<Found> no_found;
    const proto::Windows& ws = v.windows ? *v.windows : empty;
    const auto& machines = v.machines ? *v.machines : no_machines;
    g_machines = &machines;
    const auto& found = v.found ? *v.found : no_found;
    const std::vector<Item> items = panel_items(ws, machines, v.pick_buffers ? v.current_window : 0);
    const int n = static_cast<int>(items.size()), nfound = static_cast<int>(found.size());
    const bool zoom = v.zoom && v.mode == PanelMode::list;
    const bool search = v.mode == PanelMode::search;
    const bool aside = v.mode == PanelMode::keys || v.mode == PanelMode::settings || v.mode == PanelMode::themes;  // pages with nothing to preview

    // what's shown: the row under the mouse, else the selection
    int show = v.hover.hit == Hit::row || v.hover.hit == Hit::row_rename || v.hover.hit == Hit::row_close ? v.hover.index : v.selected;
    const Found* picked = nullptr;
    if (search) {
        const int f = v.hover.hit == Hit::found ? v.hover.index : v.selected;
        picked = f >= 0 && f < nfound ? &found[static_cast<std::size_t>(f)] : nullptr;
        show = picked ? picked->item : -2;
    }
    const bool shell_pick = search && picked && picked->kind == Found::Kind::buffer;
    const proto::ScreenShot* shell_shot = shell_pick ? shell_screen(ws, static_cast<std::uint32_t>(picked->target.index)) : nullptr;
    const auto tab_of = [&](int i) -> std::pair<const proto::WindowInfo*, const proto::TabInfo*> {
        if (i < 0 || i >= n) return {nullptr, nullptr};
        const Item it = items[static_cast<std::size_t>(i)];
        if (it.machine >= 0 || it.window < 0) return {nullptr, nullptr};
        const auto& w = ws.list[static_cast<std::size_t>(it.window)];
        if (it.tab >= 0) return {&w, &w.tabs[static_cast<std::size_t>(it.tab)]};
        for (const auto& t : w.tabs)
            if (t.id == w.active) return {&w, &t};
        return {&w, w.tabs.empty() ? nullptr : &w.tabs.front()};
    };
    auto [win, tab] = aside ? std::pair<const proto::WindowInfo*, const proto::TabInfo*>{} : tab_of(show);
    const bool real = tab != nullptr;
    if (!real)  // nothing with a screen selected: the tab you're on, dimmed, behind
        for (int i = 0; i < n && !tab; ++i) {
            const auto [w2, t2] = tab_of(i);
            if (w2 && t2 && w2->id == v.current_window && t2->id == v.current_tab) win = w2, tab = t2;
        }

    Canvas cv(W, H, Style{proto::kDefaultColor, proto::kDefaultColor});
    // a window (not one of its tabs): every tab of it, as cards, over its shown tab dimmed far back
    const bool win_row = real && !zoom && show >= 0 && show < n && items[static_cast<std::size_t>(show)].is_window() &&
                         items[static_cast<std::size_t>(show)].machine < 0 && win && !win->tabs.empty();
    // the list's height goes by the selection (the client scrolls it the same way), not the hover
    const bool compact_list = v.mode == PanelMode::list && !zoom && v.selected >= 0 && v.selected < n &&
                              items[static_cast<std::size_t>(v.selected)].is_window();
    if (tab) {
        // this terminal's own tab, before the server's preview of it arrives: the screen it's showing
        const bool own = win && win->id == v.current_window && tab->id == v.current_tab;
        if (shell_shot) paint_screen(cv, *shell_shot, W, H);
        else paint_screen(cv, tab->screen.rows.empty() && own && v.here ? *v.here : tab->screen, W, H);
    }
    cv.hit_rect(0, 0, W, H, Target{Hit::preview, real ? show : -1});
    if (!real && !shell_shot) cv.shade(0, 0, W, H, c::crust, 0.6f);
    if (win_row) {
        cv.shade(0, 0, W, H, c::crust, 0.82f);
        CardRect r = stage_card(W, H, search ? nfound : n, compact_list);
        std::vector<int> item_of(win->tabs.size(), show);
        for (int i = 0; i < n; ++i)
            if (items[static_cast<std::size_t>(i)].window == items[static_cast<std::size_t>(show)].window && items[static_cast<std::size_t>(i)].is_tab() &&
                items[static_cast<std::size_t>(i)].machine < 0)
                item_of[static_cast<std::size_t>(items[static_cast<std::size_t>(i)].tab)] = i;
        const int top = 2, bottom = std::max(top + 4, r.y - 1);
        tab_grid(cv, *win, item_of, 2, top, W - 4, bottom - top, v.hover, v.now_ms, win->id == v.current_window, v.current_tab, v.here);
        // the header: the window, its tabs, what's going on in them
        int busy = 0, live = 0;
        for (const auto& t : win->tabs) {
            busy += t.running || !is_shell(t.program);
            live += v.now_ms - t.active_ms < 2000;
        }
        const std::string name = " ⚡ " + fit(win->name, 24) + " ";
        std::string info = " " + std::to_string(win->tabs.size()) + (win->tabs.size() == 1 ? " tab" : " tabs");
        if (busy) info += " · " + std::to_string(busy) + " busy";
        if (live) info += " · ● " + std::to_string(live) + " live";
        info += win->id == v.current_window ? " · this window " : win->clients ? " · open elsewhere " : " ";
        const std::string hint = " click a tab to open it ";
        const int pw = text_width(name) + text_width(info) + (W >= 70 ? text_width(hint) : 0);
        int x = std::max(0, (W - pw) / 2);
        const int x0 = x;
        x = cv.text(x, 0, name, Style{c::crust, acc, true});
        cv.tint_bg(x0, 0, x - x0, acc, acc2);
        x = cv.text(x, 0, info, Style{c::subtext1, c::surface0});
        if (W >= 70) cv.text(x, 0, hint, Style{c::overlay0, c::mantle});
        cv.shade(x0 + 1, 1, std::min(pw, W - x0 - 1), 1, c::crust, 0.35f);
    }

    // A shell preview gets the same centered pill as a tab zoom, using its own identity.
    if (shell_pick && win && tab) {
        proto::TabInfo shell_tab;
        shell_tab.id = static_cast<std::uint32_t>(picked->target.index);
        shell_tab.label = picked->title;
        shell_tab.title = picked->shell.title;
        shell_tab.program = picked->shell.process == "shell prompt" ? "" : picked->shell.process;
        shell_tab.running = picked->glyph == "●";
        shell_tab.cwd = picked->shell.folder;
        shell_tab.active_ms = v.now_ms;
        shell_tab.size = tab->size;
        if (shell_shot && shell_shot->cols) shell_tab.size.cols = shell_shot->cols;
        const std::string_view hint = v.zoom ? "⌃Z back" : std::string_view{};
        tab_pill(cv, 0, 0, W, *win, shell_tab, v.now_ms, 0, 0, hint,
                 v.zoom ? PillAlign::center : PillAlign::right);
    } else if (real && !win_row) {
        int position = 0, total = 0;
        if (zoom)
            for (int i = 0; i < n; ++i)
                if (items[static_cast<std::size_t>(i)].is_tab()) {
                    ++total;
                    if (i <= show) position = total;
                }
        const std::string_view hint = zoom ? (v.zoom_parent ? "←→ flip  ↵ open  ⌃Z all tabs" : "←→ flip  ↵ open  ⌃Z back")
                                          : std::string_view{};
        tab_pill(cv, 0, 0, W, *win, *tab, v.now_ms, position, total, hint,
                 v.zoom ? PillAlign::center : PillAlign::right);
    }

    // a window on another machine, with its tabs' last lines: those, as cards
    const RemoteWin* remote = nullptr;
    std::string remote_host;
    if (!real && !aside && !zoom && show >= 0 && show < n) {
        const Item& it = items[static_cast<std::size_t>(show)];
        if (it.machine >= 0 && it.remote >= 0 && it.machine < static_cast<int>(machines.size())) {
            const Machine& mc = machines[static_cast<std::size_t>(it.machine)];
            if (it.remote < static_cast<int>(mc.windows.size()) && !mc.windows[static_cast<std::size_t>(it.remote)].cards.empty()) {
                remote = &mc.windows[static_cast<std::size_t>(it.remote)];
                remote_host = mc.host;
            }
        }
    }
    if (remote) {
        proto::WindowInfo w;
        w.name = remote->name;
        w.tabs = remote->cards;
        w.active = 0;
        const CardRect r = stage_card(W, H, search ? nfound : n, compact_list);
        std::vector<int> item_of(w.tabs.size(), show);  // (a click on any of them opens the window there)
        tab_grid(cv, w, item_of, 2, 2, W - 4, std::max(6, r.y - 3), v.hover, 0, false, 0, nullptr);
        const std::string name = " ⇄ " + fit(remote->name, 20) + " ", where = " @ " + fit(remote_host, 24) + " · " + remote->detail + " ";
        const int pw = text_width(name) + text_width(where);
        int x = std::max(0, (W - pw) / 2);
        const int x0 = x;
        x = cv.text(x, 0, name, Style{c::crust, c::teal, true});
        cv.text(x, 0, where, Style{c::subtext1, c::surface0});
        cv.shade(x0 + 1, 1, std::min(pw, W - x0 - 1), 1, c::crust, 0.35f);
    }

    // what has no screen: a box that says what ↵ will do
    if (!real && !aside && !remote && !shell_pick) {
        const int bw = std::min(W - 8, 72), bh = std::min(12, std::max(6, H / 2 - 2));
        const int bx = (W - bw) / 2, by = std::max(1, (H - stage_card(W, H, search ? nfound : n).h) / 2 - bh / 2);
        box(cv, bx, by, bw, bh);
        PanelLayout pl;
        pl.pv_x = bx + 3;
        pl.pv_y = by + 1;
        pl.pv_w = bw - 6;
        pl.pv_h = bh - 2;
        if (search && picked) {
            cv.text(pl.pv_x, pl.pv_y, picked->title, Style{c::lavender, c::base, true}, {}, pl.pv_x + pl.pv_w);
            std::string about = picked->about.empty() ? picked->detail : picked->about;
            int y = pl.pv_y + 2;
            while (!about.empty() && y < pl.pv_y + pl.pv_h - 1) {
                std::string line = fit(about, pl.pv_w);
                if (text_width(about) > pl.pv_w) {
                    line = line.substr(0, line.size() - 3);
                    if (const auto sp = line.rfind(' '); sp != line.npos && sp > 8) line.resize(sp);
                }
                cv.text(pl.pv_x, y++, line, Style{c::subtext0, c::base}, {}, pl.pv_x + pl.pv_w);
                about.erase(0, line.size());
                while (!about.empty() && about.front() == ' ') about.erase(0, 1);
            }
            cv.text(pl.pv_x, std::min(y + 1, pl.pv_y + pl.pv_h - 1), "↵  to do it", Style{c::overlay0, c::base}, {}, pl.pv_x + pl.pv_w);
        } else if (search && !v.input.empty()) {
            cv.text(pl.pv_x, pl.pv_y, "＋ a new window named “" + std::string(v.input) + "”", Style{c::green, c::base, true}, {},
                    pl.pv_x + pl.pv_w);
            cv.text(pl.pv_x, pl.pv_y + 2, "↵  to open it", Style{c::overlay0, c::base}, {}, pl.pv_x + pl.pv_w);
        } else {
            paint_preview(cv, pl, ws, items, show, v.now_ms, false);
        }
        cv.shade(bx + 2, by + bh, bw, 1, c::crust, 0.5f);
        cv.shade(bx + bw, by + 1, 2, bh, c::crust, 0.5f);
    }

    // the same floating tab-menu card, in normal and zoomed stage views
    {
        CardRect r = stage_card(W, H, search ? nfound : n, compact_list, true);
        if (aside) {  // keys, settings and themes: a taller card, centred
            const int rows = v.mode == PanelMode::keys ? 29 : v.mode == PanelMode::themes ? 24 : (v.settings ? static_cast<int>(v.settings->size()) : 10) + 7;
            r.h = std::min(H - 1, rows);
            r.x = (W - r.w) / 2;
            r.y = std::max(0, (H - r.h) / 2 - 1);
        }
        PanelView cardv = v;
        cardv.card = true;
        const int card_rows = std::max(1, r.h - 3);
        const int total_rows = search ? nfound : n + 1;
        cardv.selected = std::clamp(cardv.selected, 0, std::max(0, total_rows - 1));
        cardv.scroll = std::clamp(cardv.scroll, 0, std::max(0, total_rows - card_rows));
        if (cardv.selected < cardv.scroll) cardv.scroll = cardv.selected;
        if (cardv.selected >= cardv.scroll + card_rows) cardv.scroll = cardv.selected - card_rows + 1;
        const Canvas card = panel(cardv, r.w, r.h);
        cv.shade(r.x + 2, r.y + r.h, r.w, 1, c::crust, 0.55f);  // the shadow: below, and to the right
        cv.shade(r.x + r.w, r.y + 1, 2, r.h, c::crust, 0.55f);
        cv.blit(card, r.x, r.y);
    }
    return cv;
}

Canvas history(const proto::HistoryView& hv, int width, int height, std::uint32_t accent, std::string_view query, bool typing,
               const std::function<void(Canvas&)>& mark, bool news) {
    constexpr std::uint32_t D = proto::kDefaultColor;
    Canvas cv(width, height, Style{D, D});
    for (int r = 0; r < std::min(height, static_cast<int>(hv.shot.rows.size())); ++r) {
        int col = 0;
        for (const auto& run : hv.shot.rows[static_cast<std::size_t>(r)]) {
            std::uint32_t fg = run.fg, bg = run.bg;
            if (run.attr & proto::run_reverse) {
                std::swap(fg, bg);
                if (fg == D) fg = c::base;  // (reverse of the defaults: something visible)
                if (bg == D) bg = c::text;
            }
            const Style st{fg, bg, (run.attr & proto::run_bold) != 0, (run.attr & proto::run_dim) != 0,
                           (run.attr & proto::run_italic) != 0, (run.attr & proto::run_underline) != 0};
            for (std::size_t i = 0; i < run.text.size();) {
                char32_t cp;
                const std::size_t len = next_cp(run.text, i, cp);
                const int cw = std::max(1, text_width(run.text.substr(i, len)));
                i += len;
                if (col + cw <= width) cv.put(col, r, cp, cw, st);
                col += cw;
            }
        }
    }
    // the search's matches: all of them lit, the one you're on brighter
    for (const auto& mk : hv.marks)
        for (int x = mk.col; x < std::min<int>(mk.col + mk.len, width); ++x)
            if (mk.row < height) cv.recolor(x, mk.row, c::crust, mk.current ? c::peach : c::yellow);
    if (mark) mark(cv);  // the selection, the link under the pointer

    // an overlay scrollbar, as a native one: just the thumb, on the last column
    if (hv.total > 0 && height >= 3 && width >= 10) {
        const int all = hv.total + height;
        const int size = std::clamp(height * height / all, 1, height);
        const int top = (hv.total - std::min(hv.offset, hv.total)) * (height - size) / std::max(1, hv.total);
        for (int y = top; y < top + size && y < height; ++y) cv.text(width - 1, y, "▐", Style{c::overlay1, c::surface0});
    }

    // the pill, top right: where you are, the search, how to get back
    std::string where = hv.offset ? " ↑ " + std::to_string(hv.offset) + (hv.offset == 1 ? " line up " : " lines up ") : " at the bottom ";
    std::string how = width >= 70 ? " type or click to return · / search " : " esc back ";
    std::string q;
    if (typing || !query.empty()) {
        q = " / " + std::string(query) + (typing ? "▏" : "") + " ";
        how = hv.missed ? " no more · n/N  esc back " : typing ? " ↵ find  esc back " : " n older  N newer  esc back ";
    }
    const std::string fresh = news ? " ● new output ↓ " : "";
    const int x = std::max(0, width - 1 - text_width(where) - text_width(q) - text_width(how) - text_width(fresh) - 1);
    int e = cv.text(x, 0, where, Style{c::crust, accent, true});
    if (!q.empty()) e = cv.text(e, 0, q, Style{hv.missed ? c::red : c::text, c::surface0, true});
    if (!fresh.empty()) e = cv.text(e, 0, fresh, Style{c::green, c::surface0, true});
    cv.text(e, 0, how, Style{c::subtext0, c::surface0});
    return cv;
}

Canvas history_frame(const proto::HistoryView& hv, const proto::ScreenShot& background, int width, int height, int x, int y,
                     int frame_width, int frame_height, std::uint32_t accent, std::string_view query, bool typing,
                     const std::function<void(Canvas&)>& mark, bool news) {
    acc = accent;
    acc2 = accent;
    constexpr std::uint32_t D = proto::kDefaultColor;
    Canvas cv(width, height, Style{D, D});
    paint_screen(cv, background, width, height);
    Canvas frame = history(hv, frame_width, frame_height, accent, query, typing, mark, news);
    cv.blit(frame, x, y);
    return cv;
}

}  // namespace zero::ui
