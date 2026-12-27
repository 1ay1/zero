// The menu: windows and their tabs, shells -- a list with the
// selected one's live screen beside or above it.

#include "view_common.hpp"

namespace zero::ui {
using namespace detail;

// ── the panel ─────────────────────────────────────────────────────────────
//
//  ╭─ ⚡ zero  windows ──────────────────────────── 2 windows · 5 tabs  ✕ ─╮
//  │▌ ▣ work  · this window                         ✎ ✕ │ zero         │
//  │    │ 1 zero        nvim     ~/Projects/zero    now     │ $ make       │
//  │    ╰ 2 api         shell    ~/src/api           3m     │              │
//  │  ▢ logs · 1 tab                                        │              │
//  │  ＋ New window                                        │              │
//  │ + Tab   + Window   › Rename   ← Detach   ? Keys      ↑↓ ↵ esc │
//  ╰──────────────────────────────────────────────────────────────────╯

// Full-width window and shell lists put the live preview above the list. Other
// panels keep the compact side-by-side or preview-below layout.
constexpr int kStackedPreviewMin = 6;
constexpr int kSideBySide = 110;
constexpr int kListMin = 46, kListMax = 80;

PanelLayout panel_layout(int width, int height, int items, bool preview_above) {
    PanelLayout l;
    const int inner_w = width - 2, body_h = std::max(1, height - 3);  // borders + footer
    if (preview_above) {
        l.list_w = inner_w;
        l.list_rows = body_h;
        // The list gets every row it needs; the preview keeps at least a
        // third of the body (never under kStackedPreviewMin). Capping the
        // list at a third instead scrolled windows and "New window" out of
        // sight as soon as a few windows existed.
        const int preview_min = std::max(kStackedPreviewMin, body_h / 3);
        const int list_rows = std::min(std::max(items, 1), body_h - preview_min - 1);
        if (list_rows < 1) return l;
        const int preview_h = body_h - list_rows - 1;
        l.list_rows = list_rows;
        l.list_y = 1 + preview_h + 1;
        l.pv_x = 2;
        l.pv_y = 1;
        l.pv_w = width - 4;
        l.pv_h = preview_h;
        l.stacked = true;
        l.preview_above = true;
        return l;
    }
    l.list_w = inner_w;
    l.list_rows = body_h;
    if (inner_w >= kSideBySide) {
        l.list_w = std::clamp(inner_w * 11 / 20, kListMin, kListMax);
        l.pv_x = 1 + l.list_w + 2;  // after the list, a separator and a gap
        l.pv_y = 1;
        l.pv_w = width - 2 - l.pv_x;
        l.pv_h = body_h;
    } else if (body_h - (items + 1) - 1 >= kStackedPreviewMin) {
        l.stacked = true;
        l.list_rows = items + 1;
        l.pv_x = 2;
        l.pv_y = 1 + l.list_rows + 1;  // under a separator row
        l.pv_w = width - 4;
        l.pv_h = body_h - l.list_rows - 1;
    }
    return l;
}

int panel_height(int items, int program_rows, int width, bool full_preview) {
    if (full_preview) return std::max(8, program_rows);  // (every row but the bar's)
    const int list = items + 1;  // and the "new window" row
    const int inner_w = width - 2;
    int want = list + 3;         // borders and the footer
    if (inner_w >= kSideBySide) want = std::max(list, 14) + 3;            // room for a real preview
    else want = list + 1 + 10 + 3;                                          // list, separator, preview
    const int hi = std::max(1, std::min(std::max(8, program_rows * 65 / 100), program_rows));
    return std::clamp(want, std::min(8, hi), hi);  // (a terminal shorter than that: what it has)
}

int panel_list_rows(int height, int width, int items, bool preview_above) {
    if (width <= 0) return std::max(1, height - 3);
    return panel_layout(width, height, items, preview_above).list_rows;
}
namespace detail {

// ── the live preview ──────────────────────────────────────────────────────
//
// A tab's real screen, in its real colours: the server sends the rows that
// show something (around the cursor when there are more than fit), zero
// crops them to the box -- keeping the cursor in view -- and fades the edges
// where the screen goes on, so a cut-off line reads as "more this way"
// rather than as broken text.

std::uint32_t blend(std::uint32_t a, std::uint32_t b, float t) {
    const auto ch = [&](int sh) {
        const float x = static_cast<float>((a >> sh) & 255), y = static_cast<float>((b >> sh) & 255);
        return static_cast<std::uint32_t>(x + (y - x) * t + 0.5f) << sh;
    };
    return ch(16) | ch(8) | ch(0);
}

std::size_t next_cp(std::string_view s, std::size_t i, char32_t& cp) {
    const auto b = static_cast<unsigned char>(s[i]);
    std::size_t n = b < 0x80 ? 1 : (b >> 5) == 6 ? 2 : (b >> 4) == 14 ? 3 : (b >> 3) == 30 ? 4 : 1;
    if (i + n > s.size()) n = 1;
    cp = n == 1 ? b : b & (0x7f >> n);
    for (std::size_t k = 1; k < n; ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3f);
    return n;
}

Target g_hover;                                    // ...and what's under the mouse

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

struct GridShape {
    int cols = 1, slots = 0;
    bool overflow = false;
};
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

/// One tab as a card: a rounded frame with a shadow, its live screen inside
/// (the last lines that say something, down to the cursor -- never a top of
/// blank rows), its number and name set into the top edge with what it's
/// doing on the right, its folder and when it last spoke on the bottom edge.
/// `lifted`: the one you're on (the accent frame, the screen at full
/// brightness); `shown`: its window's current tab. `where`: a window name to
/// put before its name ("work › api"), for a card that stands alone.
void paint_card(Canvas& cv, int x, int y, int cw, int ch, const proto::TabInfo& t, int number, std::string_view where,
                const proto::ScreenShot& shot, bool lifted, bool shown, Target tt, std::int64_t now_ms) {
    if (cw < 8 || ch < 3) return;
    const std::uint32_t edge = lifted ? acc : shown ? blend(acc, c::surface2, 0.35f) : c::surface1;
    cv.shade(x + 1, y + ch, cw, 1, c::crust, lifted ? 0.6f : 0.35f);
    cv.shade(x + cw, y + 1, 1, ch, c::crust, lifted ? 0.6f : 0.35f);
    for (int r = y; r < y + ch; ++r) cv.fill(x, r, cw, Style{c::text, c::mantle}, tt);
    if (!shot.rows.empty() && cw > 2 && ch > 2) {
        proto::ScreenShot tail = shot;
        int last = shot.cursor ? static_cast<int>(shot.cursor_row) : -1;
        for (int k = static_cast<int>(shot.rows.size()) - 1; k > last; --k) {
            bool any = false;
            for (const auto& run : shot.rows[static_cast<std::size_t>(k)])
                if (run.text.find_first_not_of(' ') != std::string::npos || run.bg != proto::kDefaultColor) any = true;
            if (any) last = k;
        }
        const int first = std::max(0, last + 1 - (ch - 2));
        last = std::min(last, static_cast<int>(shot.rows.size()) - 1);  // (a cursor below the last row: those rows were blank, and dropped)
        const int from = std::min(first, static_cast<int>(shot.rows.size()));
        tail.rows.assign(shot.rows.begin() + from, shot.rows.begin() + std::max(from, last + 1));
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
    // the top edge: number chip, (window ›) name; what it's doing on the right
    const Status st = status_beside(t);
    const std::string num = " " + std::to_string(number) + " ";
    int tx = cv.text(x + 2, y, num, Style{lifted || shown ? c::crust : c::subtext0, lifted || shown ? acc : c::surface0, true});
    if (lifted || shown) cv.tint_bg(x + 2, y, text_width(num), acc, acc2);
    std::string right;
    if (st.glyph != "›") {
        right = " " + st.glyph + " " + fit(st.text, std::max(0, cw / 3));
        if (t.running && t.started_ms > 0 && now_ms > t.started_ms) right += " " + took(now_ms - t.started_ms);
        right += " ";
    }
    const int rw = text_width(right);
    tx = cv.text(tx, y, " ", Style{c::text, c::mantle});
    if (!where.empty() && cw - 10 - rw > text_width(where) + 8)
        tx = cv.text(tx, y, std::string(where) + " › ", Style{c::overlay1, c::mantle});
    tx = cv.text(tx, y, fit(t.label, std::max(1, x + cw - 4 - rw - tx)) + " ", Style{lifted || shown ? c::text : c::subtext1, c::mantle, lifted || shown});
    if (!right.empty() && x + cw - 2 - rw > tx) cv.text(x + cw - 2 - rw, y, right, Style{st.fg, c::mantle, true});
    // the bottom edge: its folder (where dim, the folder bright), and when it last spoke (or ● live)
    const bool live = now_ms - t.active_ms < 2000;
    const std::string age = live ? " ● live " : " " + ago(t.active_ms, now_ms) + " ";
    const int aw = text_width(age);
    const std::string path = fit_path(pretty_cwd(t.cwd), std::max(1, cw - 7 - aw));
    const std::size_t sep = paths::last_sep(paths::trim_seps(path));
    const std::string head = sep == std::string::npos ? std::string{} : path.substr(0, sep + 1);
    int fx = cv.text(x + 2, y + ch - 1, " " + head, Style{c::overlay1, c::mantle});
    cv.text(fx, y + ch - 1, path.substr(head.size()) + " ", Style{c::blue, c::mantle, lifted});
    cv.text(x + cw - 2 - aw, y + ch - 1, age, Style{live ? c::green : c::overlay0, c::mantle});
}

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
        const proto::ScreenShot& shot = t.screen.rows.empty() && own && t.id == own_tab && here ? *here : t.screen;
        paint_card(cv, x, y, cw, ch, t, i + 1, {}, shot, lifted, shown, tt, now_ms);
        cv.hit_rect(x, y, cw, ch, tt);
    }
}


/// What a row that isn't a screen previews (a new window, an action, a
/// setting): a card in the middle of the preview -- its glyph in the accent's
/// sheen, what it is, what it does, and the key that does it.
void preview_card(Canvas& cv, int x0, int y0, int pw, int ph, std::string_view glyph, std::uint32_t tint, std::string_view title,
                  std::string about, std::string_view key, std::string_view does, Target click = {}) {
    if (pw < 16 || ph < 3) return;
    const int cw = std::min(pw - 4, std::clamp(text_width(title) + 14, 48, 64));
    // the words, wrapped to the card
    std::vector<std::string> lines;
    while (!about.empty() && static_cast<int>(lines.size()) < 6) {
        std::string line = fit(about, cw - 11);
        if (text_width(about) > cw - 11) {
            line = line.substr(0, line.size() - 3);  // (drop the ellipsis: break at a space)
            if (const auto sp = line.rfind(' '); sp != line.npos && sp > 8) line.resize(sp);
        }
        lines.push_back(line);
        about.erase(0, line.size());
        while (!about.empty() && about.front() == ' ') about.erase(0, 1);
    }
    const int ch = std::min(ph - 1, 5 + static_cast<int>(lines.size()) + (key.empty() ? 0 : 2));
    const int x = x0 + (pw - cw) / 2, y = y0 + std::max(0, (ph - ch) / 2);
    cv.shade(x + 1, y + ch, cw, 1, c::crust, 0.35f);
    cv.shade(x + cw, y + 1, 1, ch, c::crust, 0.35f);
    for (int r = y; r < y + ch; ++r) cv.fill(x, r, cw, Style{c::text, c::mantle});
    const Style b{c::surface1, c::mantle};
    for (int k = x + 1; k < x + cw - 1; ++k) cv.text(k, y, "─", b), cv.text(k, y + ch - 1, "─", b);
    for (int r = y + 1; r < y + ch - 1; ++r) cv.text(x, r, "│", b), cv.text(x + cw - 1, r, "│", b);
    cv.text(x, y, "╭", b), cv.text(x + cw - 1, y, "╮", b), cv.text(x, y + ch - 1, "╰", b), cv.text(x + cw - 1, y + ch - 1, "╯", b);
    int yy = y + 2;
    const std::string chip = " " + std::string(glyph) + " ";
    const int gx = cv.text(x + 3, yy, chip, Style{c::crust, tint, true});
    cv.tint_bg(x + 3, yy, gx - x - 3, tint, mix(tint, acc2, 0.5f));
    cv.text(gx + 1, yy, title, Style{c::text, c::mantle, true}, {}, x + cw - 2);
    yy += 2;
    for (const auto& l : lines) cv.text(gx + 1, yy++, l, Style{c::subtext0, c::mantle}, {}, x + cw - 2);
    if (!key.empty() && yy + 1 < y + ch) {
        const int kx = cv.text(gx, yy + 1, " " + std::string(key) + " ", Style{c::text, c::surface1, true});
        cv.text(kx + 1, yy + 1, does, Style{c::overlay1, c::mantle}, {}, x + cw - 2);
    }
    if (click.hit != Hit::none) cv.hit_rect(x, y, cw, ch, click);  // (what it says it does, a click does)
}

void paint_preview(Canvas& cv, const PanelLayout& L, const proto::Windows& ws, const std::vector<Item>& items, int show,
                   std::int64_t now_ms) {
    const int n = static_cast<int>(items.size());
    const int x0 = L.pv_x, y0 = L.pv_y, pw = L.pv_w, ph = L.pv_h;
    // The stage: a well in the panel, a shade darker, where what's selected
    // stands as a card -- the panel's list on one side of the depth, the
    // live screens on the other.
    for (int r = y0; r < y0 + ph; ++r) cv.fill(x0 - 1, r, pw + 2, Style{c::text, c::crust});
    if (show < 0 || show >= n) {  // the "new window" row
        preview_card(cv, x0, y0, pw, ph, "＋", c::green, "New window",
                     "One tab, in this folder. Like every window, it keeps running when you leave.",
                     "↵", "name it");
        return;
    }
    const Item it = items[static_cast<std::size_t>(show)];
    const auto& w = ws.list[static_cast<std::size_t>(it.window)];
    // (a frame previews its tab: every frame, as it is)
    const proto::TabInfo* t = nullptr;  // a window previews the tab it shows
    if (it.tab >= 0) t = &w.tabs[static_cast<std::size_t>(it.tab)];
    else
        for (const auto& x : w.tabs)
            if (x.id == w.active) t = &x;
    if (!t && !w.tabs.empty()) t = &w.tabs.front();
    if (!t) return;
    if (it.is_window() && w.tabs.size() > 1 && pw >= 20 && ph >= 6) {  // a window: all its tabs, as cards
        int x = cv.text(x0 + 1, y0, " ⚡ ", Style{c::crust, acc, true});
        cv.tint_bg(x0 + 1, y0, x - x0 - 1, acc, acc2);
        x = cv.text(x, y0, " " + w.name + " ", Style{c::text, c::surface0, true}, {}, x0 + pw);
        cv.text(x + 1, y0, std::to_string(w.tabs.size()) + " tabs · click one to open it", Style{c::overlay0, c::crust}, {}, x0 + pw);
        std::vector<int> item_of(w.tabs.size(), show);
        for (int i = 0; i < n; ++i)
            if (items[static_cast<std::size_t>(i)].window == it.window && items[static_cast<std::size_t>(i)].is_tab())
                item_of[static_cast<std::size_t>(items[static_cast<std::size_t>(i)].tab)] = i;
        tab_grid(cv, w, item_of, x0, y0 + 2, pw, ph - 2, g_hover, now_ms, false, 0, nullptr);
        return;
    }
    // A tab (or one of its frames): the tab, as one card on the stage, its
    // live screen inside -- the same card a window's tabs are, only bigger.
    int number = it.tab + 1;
    if (it.tab < 0)
        for (std::size_t k = 0; k < w.tabs.size(); ++k)
            if (&w.tabs[k] == t) number = static_cast<int>(k) + 1;
    const bool roomy = ph >= 6 && pw >= 30;
    const int cx = roomy ? x0 + 1 : x0 - 1, cy = roomy ? y0 + 1 : y0;
    const int cw = roomy ? pw - 2 : pw + 2, ch = roomy ? ph - 2 : ph;  // (centred: its shadow is the right margin)
    paint_card(cv, cx, cy, cw, ch, *t, number, w.name, t->screen, true, true, Target{Hit::preview, show}, now_ms);
}

namespace {
Element input_row(int list_w, std::string_view glyph, std::uint32_t accent, std::string_view input, std::string_view hint,
                  int indent = 0, std::string_view placeholder = {}) {
    std::vector<Element> k;
    k.push_back(span("▌", ink(accent, c::surface0)));
    k.push_back(span(std::string(static_cast<std::size_t>(indent), ' ') + " " + std::string(glyph) + " ", ink(accent, c::surface0, true)));
    k.push_back(span(fit(input, list_w - 8 - indent - text_width(hint)), ink(c::text, c::surface0, true), Target{Hit::input, -1}));
    k.push_back(span("▏", ink(acc, c::surface0)));
    if (input.empty() && !placeholder.empty())  // (what it'll be called if left empty)
        k.push_back(span(fit(placeholder, std::max(0, list_w - 10 - indent - text_width(hint))), ink(c::overlay0, c::surface0).with_italic()));
    k.push_back(spacer(c::surface0));
    k.push_back(span(std::string(hint), ink(c::overlay1, c::surface0)));
    return cell_box(list_w, c::surface0, std::move(k));
}
}  // namespace

}  // namespace detail

Canvas panel(const PanelView& v, int width, int height) {
    acc = v.accent;
    acc2 = v.accent2;
    static const proto::Windows empty;
    const proto::Windows& ws = v.windows ? *v.windows : empty;
    g_hover = v.hover;
    const std::vector<Item> items = panel_items(ws);
    const int n = static_cast<int>(items.size());
    int ntabs = 0;
    for (const auto& w : ws.list) ntabs += static_cast<int>(w.tabs.size());
    const auto hov = [&](Target t) { return v.hover == t; };
    const int W = width, H = height;
    const int inner_w = W - 2;
    const int rows = std::max(1, H - 3);  // body rows (keys, settings)
    const bool search = v.mode == PanelMode::search;
    static const std::vector<Found> no_found;
    const auto& found = v.found ? *v.found : no_found;
    const int nfound = static_cast<int>(found.size());
    const bool preview_above = map_shaped(v.mode);  // (naming, renaming, a question, find: the map's shape, kept)
    const int layout_items = search ? std::max(nfound, 1) : map_rows(v.mode, n);
    PanelLayout L = panel_layout(W, H, layout_items, preview_above);
    const int list_w = L.list_w;
    // the row the preview shows: what's under the mouse, else the selection
    int show = v.hover.hit == Hit::row || v.hover.hit == Hit::row_rename || v.hover.hit == Hit::row_close
                   ? v.hover.index
                   : v.selected;
    const Found* picked = nullptr;  // search: the result the preview is about
    if (search) {
        const int f = v.hover.hit == Hit::found ? v.hover.index : v.selected;
        picked = f >= 0 && f < nfound ? &found[static_cast<std::size_t>(f)] : nullptr;
        show = picked && picked->item >= 0 ? picked->item : -2;
    }

    // ── body
    Element body;
    if (v.mode == PanelMode::keys) {
        body = keys_view(v, inner_w, rows);
    } else if (v.mode == PanelMode::settings) {
        body = settings_view(v, inner_w, rows);
    } else if (search) {
        // results: what it is, its name with the matched letters lit, and
        // where / what it does, dimmer, on the right
        std::vector<Element> lrows;
        for (int r = 0; r < L.list_rows; ++r) {
            const int i = v.scroll + r;
            if (i >= nfound) {
                if (i == 0 && nfound == 0)
                    lrows.push_back(cell_box(list_w, c::base, {span(std::string("   nothing matches — ↵ makes a window called that"), ink(c::overlay0, c::base))}));
                else
                    lrows.push_back(cell_box(list_w, c::base, {}));
                continue;
            }
            const Found& f = found[static_cast<std::size_t>(i)];
            const Target t{Hit::found, i};
            const bool sel = i == v.selected, hv = hov(t);
            const std::uint32_t rb = sel ? c::surface0 : hv ? c::mantle : c::base;
            const char* glyph = "⚡";
            std::uint32_t gc = acc;
            switch (f.kind) {
                case Found::Kind::window: glyph = "▢", gc = c::teal; break;
                case Found::Kind::tab: glyph = "❯", gc = c::green; break;
                case Found::Kind::action: glyph = "⚡", gc = acc; break;
                case Found::Kind::setting: glyph = "✦", gc = c::yellow; break;
            }
            if (!f.glyph.empty()) glyph = f.glyph.c_str(), gc = c::green;
            std::vector<Element> k;
            k.push_back(span(sel ? "▌" : " ", ink(acc, rb)));
            k.push_back(span(std::string(" ") + glyph + " ", ink(gc, rb, true)));
            const int detail_w = std::min(text_width(f.detail), std::max(0, list_w / 2 - 2));
            const int title_w = list_w - 6 - detail_w - 2;
            const std::string title = fit(f.title, title_w);
            std::vector<Element> title_parts;
            std::string run;
            bool lit = false;
            const auto flush = [&] {
                if (!run.empty())
                    title_parts.push_back(span(std::exchange(run, {}), lit ? ink(acc, rb, true).with_underline() : ink(sel ? c::text : c::subtext1, rb, sel)));
            };
            for (std::size_t b = 0; b < title.size(); ++b) {
                const bool h = std::ranges::find(f.hits, static_cast<std::uint16_t>(b)) != f.hits.end();
                const bool cont = (static_cast<unsigned char>(title[b]) & 0xc0) == 0x80;
                if (!cont && h != lit) {
                    flush();
                    lit = h;
                }
                run += title[b];
            }
            flush();
            {
                for (Element& part : title_parts) k.push_back(std::move(part));
                k.push_back(spacer(rb));
                if (detail_w > 0) k.push_back(span(fit(f.detail, detail_w) + " ", ink(c::overlay0, rb)));
            }
            lrows.push_back(cell_box(list_w, rb, std::move(k), t));
        }
        Element list_col = vstack().width(m::Dimension::fixed(list_w)).bg(col(c::base))(std::move(lrows));
        if (L.preview_above) {
            std::vector<Element> top_rows;
            for (int y = 1; y < L.list_y; ++y) top_rows.push_back(cell_box(list_w, c::base, {span(" ", ink(c::base, c::base))}));
            Element top = vstack().width(m::Dimension::fixed(list_w)).bg(col(c::base))(std::move(top_rows));
            body = vstack().grow(1).bg(col(c::base))(std::move(top), std::move(list_col), spacer(c::base));
        } else if (L.stacked) {
            body = vstack().grow(1).bg(col(c::base))(std::move(list_col), spacer(c::base));
        } else {
            body = hstack().grow(1).bg(col(c::base))(std::move(list_col), spacer(c::base));
        }
    } else {
        const int name_w = std::clamp(list_w / 5, list_w < 50 ? 6 : 8, 18), age_w = 5;
        // the status column takes room only when some tab has something to say
        // (shells at their prompt everywhere: the folders sit by the names)
        bool any_status = false;
        for (const auto& w_ : ws.list)
            for (const auto& t_ : w_.tabs) any_status = any_status || status_of(t_).glyph != "›";
        const int act_w = any_status ? std::clamp(list_w / 5, 8, 22) : 0;
        const int created_w = list_w >= 60 ? 8 : 0, created_gap = created_w ? 1 : 0;

        std::vector<Element> lrows;
        for (int r = 0; r < L.list_rows; ++r) {
            const int i = v.scroll + r;
            if (i > n) {
                lrows.push_back(cell_box(list_w, c::base, {}));
                continue;
            }
            const bool sel = i == v.selected;
            std::vector<Element> k;
            if (i == n) {  // "＋ New window" (or its name field)
                const Target t{Hit::new_row, -1};
                if (v.mode == PanelMode::input_new) {
                    lrows.push_back(input_row(list_w, "＋", c::green, v.input, "", 0, "a name for the new window, or just ↵"));
                } else {
                    const std::uint32_t rb = sel ? c::surface0 : hov(t) ? c::mantle : c::base;
                    k.push_back(span(sel ? "▌" : " ", ink(acc, rb)));
                    k.push_back(span(" ＋ ", ink(c::green, rb, true)));
                    k.push_back(span("New window", ink(sel || hov(t) ? c::text : c::subtext0, rb)));
                    k.push_back(spacer(rb));
                    lrows.push_back(cell_box(list_w, rb, std::move(k), t));
                }
                continue;
            }
            const Item it = items[static_cast<std::size_t>(i)];
            const auto& w = ws.list[static_cast<std::size_t>(it.window)];
            const bool this_window = w.id == v.current_window;
            const Target t{Hit::row, i};
            const Target rn{Hit::row_rename, i}, cl{Hit::row_close, i};
            const bool hv = hov(t) || hov(rn) || hov(cl);
            // a window's row is a band, a shade darker: it heads its tabs
            const std::uint32_t rest = it.is_window() ? c::mantle : c::base;
            const std::uint32_t rb = sel ? c::surface0 : hv ? (it.is_window() ? c::surface0 : c::mantle) : rest;
            // ✕ on a frame, asked: what would end, and the choices
            const auto shell_confirm = [&](const std::string& what) {
                const Target yes{Hit::confirm_yes, i}, no{Hit::confirm_no, i};
                k.push_back(span("▌", ink(c::red, c::surface0)));
                k.push_back(span("        ✕ ", ink(c::red, c::surface0, true)));
                k.push_back(span("Close this frame? ", ink(c::text, c::surface0, true)));
                if (const int left = list_w - 9 - 18 - 13 - 14 - 2; left >= 10) k.push_back(span(fit(what + " is running", left), ink(c::peach, c::surface0)));
                k.push_back(spacer(c::surface0));
                k.push_back(choice("↵", "Close it", true, yes, hov(yes)));
                k.push_back(span(" ", ink(c::text, c::surface0)));
                k.push_back(choice("esc", "Keep it", false, no, hov(no)));
                k.push_back(span(" ", ink(c::text, c::surface0)));
                lrows.push_back(cell_box(list_w, c::surface0, std::move(k)));
            };
            // the end of a frame row: its ✕ when hovered or selected
            const auto row_end = [&] {
                if (this_window && (sel || hv)) k.push_back(span(" ✕ ", ink(hov(cl) ? c::crust : c::red, hov(cl) ? c::red : rb, true), cl));
                else k.push_back(span("   ", ink(c::text, rb)));
                k.push_back(span(" ", ink(c::text, rb)));
            };
            if (it.is_frame()) {  // a frame of a split tab: the shell it shows
                const auto& tb = w.tabs[static_cast<std::size_t>(it.tab)];
                const bool keys_here = it.frame == tb.focus_frame;
                const auto fi = static_cast<std::size_t>(it.frame);
                const bool running = fi < tb.frame_running.size() && tb.frame_running[fi] == 2;  // (as its title says: an open editor isn't "running")
                const std::string name = fi < tb.frame_labels.size() ? tb.frame_labels[fi] : std::string("shell");
                if (v.mode == PanelMode::confirm_close && v.target == i) {
                    shell_confirm(name);
                    continue;
                }
                // under its tab, indented: "◆ frame 2  tests" -- the word says what the row is
                k.push_back(span(sel ? "▌" : " ", ink(acc, rb)));
                k.push_back(span("       ", ink(c::text, rb)));
                k.push_back(span(keys_here ? "◆ " : "◇ ", ink(keys_here ? acc : c::surface2, rb)));
                k.push_back(span("frame " + std::to_string(it.frame + 1) + "  ", ink(keys_here ? acc : c::overlay1, rb, keys_here)));
                k.push_back(span(fit(name, name_w), ink(keys_here ? c::text : c::subtext1, rb, keys_here)));
                std::string note = running ? "  ● running" : "";
                if (keys_here) note += "  · has the keys";
                k.push_back(span(fit(note, std::max(0, list_w - name_w - 26)), ink(running ? c::green : c::overlay0, rb)));
                k.push_back(spacer(rb));
                row_end();
                lrows.push_back(cell_box(list_w, rb, std::move(k), t));
                continue;
            }
            const bool is_tab = it.tab >= 0;
            const proto::TabInfo* tab = is_tab ? &w.tabs[static_cast<std::size_t>(it.tab)] : nullptr;
            const std::string what = is_tab ? "tab " + tab->label : "window " + w.name;
            const int indent = is_tab ? 3 : 0;

            if (v.mode == PanelMode::confirm_close && v.target == i) {
                // the question, on the row it's about: what ends, then the two choices with their keys
                const Target yes{Hit::confirm_yes, i}, no{Hit::confirm_no, i};
                k.push_back(span("▌", ink(c::red, c::surface0)));
                k.push_back(span(std::string(static_cast<std::size_t>(indent), ' ') + " ✕ ", ink(c::red, c::surface0, true)));
                const std::string yes_l = is_tab ? "Close tab" : "Close window";
                const int room = list_w - indent - 4 - (3 + text_width(yes_l) + 2) - 1 - (5 + 9) - 2;  // (after ▌ ✕ and the two choices)
                const std::string q = "Close " + what + "?";
                k.push_back(span(fit(q, room), ink(c::text, c::surface0, true)));
                std::string why;
                if (!is_tab && w.tabs.size() > 1) why = "its " + std::to_string(w.tabs.size()) + " tabs end";
                else if (is_tab && tab->any_busy) why = tab->running && !tab->command.empty() ? tab->command + " is running" : "something is running";
                if (const int left = room - text_width(q) - 2; !why.empty() && left >= 10) k.push_back(span("  " + fit(why, left), ink(c::peach, c::surface0)));
                k.push_back(spacer(c::surface0));
                k.push_back(choice("↵", yes_l, true, yes, hov(yes)));
                k.push_back(span(" ", ink(c::text, c::surface0)));
                k.push_back(choice("esc", "Keep it", false, no, hov(no)));
                k.push_back(span(" ", ink(c::text, c::surface0)));
                lrows.push_back(cell_box(list_w, c::surface0, std::move(k)));
                continue;
            }
            if (v.mode == PanelMode::input_rename && v.target == i) {
                lrows.push_back(input_row(list_w, "✎", c::blue, v.input, "", indent,
                                          !is_tab || !tab ? std::string{} : tab->name.empty() ? tab->label + " · automatic" : std::string("empty: named automatically")));
                continue;
            }

            const bool tools = sel || hv;
            const int tools_w = 7;  // always reserved: hovering doesn't shift the columns
            k.push_back(span(sel ? "▌" : " ", ink(acc, rb)));
            if (!is_tab) {
                // a window: ⚡ and its name, how many tabs, and where it is -- a pill
                const bool shown = w.clients > 0;
                k.push_back(span(" ⚡ ", ink(this_window ? acc : c::overlay1, rb, true)));
                k.push_back(span(fit(w.name, std::max(name_w, list_w / 3)), ink(this_window ? c::text : c::subtext1, rb, true)));
                k.push_back(span("  " + std::to_string(w.tabs.size()) + (w.tabs.size() == 1 ? " tab" : " tabs"), ink(c::overlay0, rb)));
                k.push_back(spacer(rb));
                const std::uint32_t pill = sel || hv ? c::surface1 : c::surface0;
                const std::string state = this_window ? " ● here " : shown ? " ● open elsewhere " : " ○ in the background ";
                if (list_w >= 40)
                    k.push_back(span(state, ink(this_window ? c::green : shown ? c::teal : c::overlay1, pill, this_window)));
                k.push_back(span(" ", ink(c::text, rb)));
            } else {
                const bool cur = this_window && tab->id == v.current_tab;
                // when it's tight, the folder matters more than the status -- but a
                // folder cut to a few letters says nothing: then the status takes it
                bool show_act = act_w > 0 && list_w - (7 + 3 + name_w + 1 + act_w + 1) - 2 - age_w - 1 - created_w - created_gap - tools_w >= 12;
                int cwd_w = std::max(0, list_w - (7 + 3 + name_w + 1 + (show_act ? act_w + 1 : 0)) - 2 - age_w - 1 - created_w - created_gap - tools_w);
                int my_act_w = act_w;
                if (cwd_w < 8 && act_w > 0) {
                    show_act = true;
                    my_act_w = std::max(4, list_w - (7 + 3 + name_w + 1) - 1 - age_w - 1 - created_w - created_gap - tools_w);
                    cwd_w = -2;
                }
                // a running command: how long so far; otherwise when it last spoke
                const bool timing = tab->running && tab->started_ms > 0 && v.now_ms > tab->started_ms;
                // (under a minute everything says "now": nothing worth a column)
                const bool quiet = !timing && v.now_ms - tab->active_ms < 60'000;
                const std::string age = timing ? took(v.now_ms - tab->started_ms) : quiet ? std::string{} : ago(tab->active_ms, v.now_ms);
                // its number as a keycap (⌃A 1 goes there): the accent's on the one you're on
                const std::string num = " " + std::to_string(it.tab + 1) + " ";
                k.push_back(span("  ", ink(c::text, rb)));
                k.push_back(span(num, ink(cur ? c::crust : sel ? c::text : c::subtext0, cur ? acc : sel ? c::surface1 : c::surface0, true)));
                // (two digits: the column stays; three: the gap goes, so the name
                // still starts where it did)
                if (num.size() == 3) k.push_back(span(" ", ink(c::text, rb)));
                if (num.size() <= 4) k.push_back(span(" ", ink(c::text, rb)));
                k.push_back(cell_box(name_w + 1, rb, {span(fit(tab->label, name_w), ink(cur || sel ? c::text : c::subtext1, rb, cur || sel))}));
                if (show_act) {
                    const Status st = status_beside(*tab);
                    if (st.glyph == "›")  // a shell at its prompt: nothing to say
                        k.push_back(cell_box(my_act_w + 1, rb, {}));
                    else
                        k.push_back(cell_box(my_act_w + 1, rb,
                                             {span(st.glyph + " ", ink(st.fg, rb, true)),
                                              span(fit(st.text, my_act_w - text_width(st.glyph) - 1), ink(c::subtext1, rb))}));
                }
                if (cwd_w >= 0) {
                    // the folder: where it is dim, the folder itself bright ("~/src/" "api");
                    // nothing at all when the tab's name already is the whole of it ("~")
                    const std::string cwd = pretty_cwd(tab->cwd);
                    if (cwd == tab->label) {
                        k.push_back(cell_box(cwd_w + 2, rb, {}));
                    } else {
                        const std::string shown = fit_path(cwd, cwd_w);
                        const std::size_t sep = paths::last_sep(paths::trim_seps(shown));
                        const std::string head = sep == std::string::npos ? std::string{} : shown.substr(0, sep + 1);
                        k.push_back(cell_box(cwd_w + 2, rb, {span(head, ink(c::overlay0, rb)), span(shown.substr(head.size()), ink(c::blue, rb))}));
                    }
                }
                k.push_back(cell_box(age_w, rb, {spacer(rb), span(created_w ? age : compact_created(tab->created_ms, v.now_ms), ink(timing ? c::yellow : c::overlay0, rb))}));
                if (created_w) {
                    k.push_back(span(" ", ink(c::text, rb)));
                    k.push_back(cell_box(created_w, rb, {span(created_label(tab->created_ms, v.now_ms), ink(c::overlay0, rb))}));
                }
                k.push_back(spacer(rb));
            }
            if (tools) {
                k.push_back(span(" ✎ ", ink(hov(rn) ? c::crust : c::blue, hov(rn) ? c::blue : rb, true), rn));
                k.push_back(span(" ✕ ", ink(hov(cl) ? c::crust : c::red, hov(cl) ? c::red : rb, true), cl));
            } else {
                k.push_back(span("      ", ink(c::text, rb)));
            }
            lrows.push_back(cell_box(list_w, rb, std::move(k), t));
        }
        Element list_col = (vstack().width(m::Dimension::fixed(list_w)).bg(col(c::base))(std::move(lrows)) |
                            m::dsl::hit(hid(Target{Hit::list, -1})))
                               .build();

        // the preview is painted onto the canvas afterwards (paint_preview)
        if (L.preview_above) {
            std::vector<Element> top_rows;
            for (int y = 1; y < L.list_y; ++y)
                top_rows.push_back(cell_box(list_w, c::base, {span(" ", ink(c::base, c::base))}));
            Element top = vstack().width(m::Dimension::fixed(list_w)).bg(col(c::base))(std::move(top_rows));
            body = vstack().grow(1).bg(col(c::base))(std::move(top), std::move(list_col), spacer(c::base));
        } else if (L.stacked) {
            body = vstack().grow(1).bg(col(c::base))(std::move(list_col), spacer(c::base));
        } else {
            body = hstack().grow(1).bg(col(c::base))(std::move(list_col), spacer(c::base));
        }
    }

    // ── footer: buttons on the left, hints on the right
    std::vector<Element> foot;
    {
        struct B {
            std::string label, mid, icon;  // as wide as it fits: "◆ Settings", "✦ Set", "✦"
            Hit h;
            std::uint32_t accent;
        };
        // (symbols every coding font has, one cell each: no fallback font, no gaps)
        // each button says its key first: what you can click, you can type
        const B buttons[] = {{"c New tab", "c Tab", "c", Hit::btn_new, c::green},
                             {"w New window", "w Window", "w", Hit::btn_window, c::teal},
                             {"r Rename", "r Rename", "r", Hit::btn_rename, c::blue},
                             {"d Detach", "d Detach", "d", Hit::btn_detach, c::peach},
                             {"? Keys", "? Keys", "?", Hit::btn_keys, c::lavender},
                             {"o Settings", "o Settings", "o", Hit::btn_settings, c::yellow}};
        const auto width_of = [&](auto pick) {
            int w = 0;
            for (const auto& b : buttons) w += text_width(pick(b)) + 3;
            return w;
        };
        const auto full = [](const B& b) -> const std::string& { return b.label; };
        // the keys for what's selected, as chips: "↵ open  x close".
        // Always shown (they're how you use the panel); the buttons take what's left
        using KeyHint = std::pair<std::string, std::string>;  // key, what it does
        const Item* sel_it = !search && v.selected >= 0 && v.selected < n ? &items[static_cast<std::size_t>(v.selected)] : nullptr;
        const bool mine = sel_it && sel_it->window >= 0 && ws.list[static_cast<std::size_t>(sel_it->window)].id == v.current_window;
        std::vector<KeyHint> hints;
        if (v.mode == PanelMode::keys) hints = {{"esc", "back"}};
        else if (v.mode == PanelMode::input_rename) hints = {{"↵", "save"}, {"esc", "cancel"}};
        else if (v.mode == PanelMode::input_new) hints = {{"↵", "open it"}, {"esc", "cancel"}};
        else if (search) hints = {{"↑↓", "pick"}, {"↵", "go"}, {"esc", "back"}};
        else if (v.mode == PanelMode::settings) hints = {{"↑↓", "setting"}, {"←→", "change"}, {"⇥", "section"}, {"⌫", "default"}, {"esc", "back"}};
        else if (sel_it && sel_it->is_frame())
            hints = mine ? std::vector<KeyHint>{{"↵", "go to frame"}, {"x", "close frame"}, {"esc", "close"}}
                         : std::vector<KeyHint>{{"↵", "go to frame"}, {"esc", "close"}};
        else if (sel_it && sel_it->is_tab())
            hints = {{"↵", "open tab"}, {"x", "close tab"}, {"/", "find"}, {"esc", "close"}};
        else if (sel_it && sel_it->is_window())
            hints = {{"↵", "open window"}, {"x", "close window"}, {"/", "find"}, {"esc", "close"}};
        else hints = {{"↵", "open"}, {"/", "find"}, {"esc", "close"}};
        // drop words, then whole hints, until they fit the width they're given
        const auto hints_w = [&](bool words) {
            int w = 0;
            for (const auto& [kk, what] : hints) w += text_width(kk) + 2 + (words ? 1 + text_width(what) : 0) + 2;
            return w;
        };
        bool words = true;
        // What the selected row does (↵, x, /, esc) comes first: the buttons
        // (new tab, new window, …) are always a key away, and take what's left.
        const auto crowded = [&] { return hints_w(words) > inner_w - 4; };
        // Fit the width given: whole hints go first (the least needed: those
        // in the middle), keeping ↵ and esc with their words -- a row of bare
        // keys ("↵  x  /  esc") says nothing. Only then do the words go.
        while (!hints.empty() && crowded()) {
            if (hints.size() > 2) hints.erase(hints.end() - 2);
            else if (words) words = false;
            else if (hints_w(words) > inner_w - 4 && hints.size() > 1) hints.erase(hints.end() - 2);
            else break;
        }
        const int room = inner_w - hints_w(words) - 2;
        const int tier = width_of(full) <= room ? 0 : 1;
        // as many as fit, in order (a couple squeezed beside the keys would
        // only crowd them); bare letters would say nothing. Only in the list
        // itself: typing a name or a search, the letters go into the field,
        // and the keys and settings pages would get a second menu (esc goes back).
        const bool show_buttons = room >= 30 && v.mode == PanelMode::list;
        int used = 0;
        for (const auto& b : buttons) {
            if (!show_buttons) break;  // (showing a shell here: the keys are what matter)
            const Target t{b.h, -1};
            const std::string& label = tier == 0 ? b.label : b.mid;
            if (used + text_width(label) + 3 > room) break;  // (the keys first: buttons only where they fit)
            foot.push_back(foot_button(label, t, hov(t)));
            foot.push_back(span(" ", ink(c::text, c::base)));
            used += text_width(label) + 3;
        }
        foot.push_back(spacer(c::base));
        for (const auto& [kk, what] : hints) {
            foot.push_back(span(" " + kk + " ", ink(c::text, c::surface1, true)));
            if (words) foot.push_back(span(" " + what, ink(c::subtext0, c::base)));
            foot.push_back(span("  ", ink(c::text, c::base)));
        }
    }

    const Element root = vstack()
                             .width(m::Dimension::fixed(W))
                             .height(m::Dimension::fixed(H))
                             .bg(col(c::base))
                             .border(m::BorderStyle::Round, col(c::surface2))(
                                 std::move(body), hstack().bg(col(c::base))(std::move(foot)));
    Canvas cv = raster(root, W, H, c::text, c::base);

    // ── the keys screen's splash: the website's logo, its tagline
    if (v.mode == PanelMode::keys) {
        const KeysPlan plan = keys_plan(inner_w, rows);
        if (plan.logo > 0) {
            const int ly = 1 + 1;  // under the border, a row of air
            paint_logo(cv, 1, inner_w, ly, plan.logo, acc, acc2);
            const std::string tag = "terminal tabs that survive · scrollback that stays yours";
            const int ty = ly + (plan.logo == 2 ? 8 : 5);
            const int tw = text_width(tag);
            if (tw <= inner_w - 2) {
                const int tx0 = 1 + (inner_w - tw) / 2;
                cv.text(tx0, ty, tag, Style{c::subtext0, c::base});
                const int dot = tx0 + text_width("terminal tabs that survive ");
                cv.text(dot, ty, "·", Style{acc, c::base, true});
            }
        }
    }

    // ── title and the close button, set into the top border
    int tx = cv.text(2, 0, " zero ", Style{c::crust, acc, true});
    cv.tint_bg(2, 0, tx - 2, acc, acc2);
    tx = cv.text(tx, 0,
                 v.mode == PanelMode::keys       ? " keys & mouse "
                 : v.mode == PanelMode::settings ? " settings "
                 : search                        ? " find "
                                                 : " windows ",
                 Style{c::subtext1, c::base, true});
    const int nw_ = static_cast<int>(ws.list.size());
    const std::string info = " " + std::to_string(nw_) + (nw_ == 1 ? " window" : " windows") + " · " + std::to_string(ntabs) +
                             (ntabs == 1 ? " tab " : " tabs ");
    const bool show_info = W >= 92;
    {
        // the search field, in the title: always there to click
        const Target st{Hit::search, -1};
        const int fx0 = tx + 1;
        const int room = W - 2 - 5 - (show_info ? text_width(info) : 0) - 2 - fx0;
        const int field_w = std::min(std::clamp(W / 3, 18, 44), room);
        if (field_w >= 16) {
            const bool h = hov(st);
            const std::uint32_t fb = search ? c::surface0 : h ? c::surface0 : c::mantle;
            cv.fill(fx0, 0, field_w, Style{c::text, fb}, st);
            int x = cv.text(fx0, 0, " ⌕ ", Style{search ? acc : c::overlay1, fb, true}, st);
            if (search) {
                x = cv.text(x, 0, fit(v.input, field_w - 5), Style{c::text, fb, true}, st, fx0 + field_w - 1);
                cv.text(x, 0, "▏", Style{acc, fb}, st);
            } else {
                x = cv.text(x, 0, "find anything ", Style{c::overlay0, fb}, st, fx0 + field_w - 3);
                cv.text(x, 0, " / ", Style{c::subtext0, c::surface1, true}, st, fx0 + field_w);
            }
        }
    }
    {
        const Target close{Hit::btn_close, -1};
        const int cw = 5;
        if (show_info) cv.text(W - 2 - cw - text_width(info), 0, info, Style{c::overlay1, c::base});
        cv.text(W - 2 - cw, 0, "  ✕  ", Style{hov(close) ? c::crust : c::overlay1, hov(close) ? c::red : c::base, true}, close);
    }
    if (v.mode != PanelMode::keys && v.mode != PanelMode::settings) {
        // scroll hints in the list's last column (it starts at 1, after the
        // border): the one every row leaves blank
        {
            const int total = search ? nfound : n + 1;
            if (v.scroll > 0) cv.text(list_w, L.list_y, "▲", Style{c::overlay0, c::base});
            if (v.scroll + L.list_rows < total) cv.text(list_w, L.list_y + L.list_rows - 1, "▼", Style{c::overlay0, c::base});
        }
        if (L.pv_w > 0) {
            // the separator, then the live screen of what's selected
            if (L.stacked) {
                if (!L.preview_above)  // (above: the stage's own shade is the edge)
                    for (int x = 1; x < W - 1; ++x) cv.text(x, L.pv_y - 1, "─", Style{c::surface0, c::base});
            } else
                for (int y = 1; y < H - 2; ++y) cv.text(1 + list_w, y, "│", Style{c::surface0, c::base});
            if (search && show == -2) {
                // an action or a setting: say what ↵ will do
                if (picked) {
                    const int f = v.hover.hit == Hit::found ? v.hover.index : v.selected;
                    const bool setting = picked->kind == Found::Kind::setting;
                    preview_card(cv, L.pv_x, L.pv_y, L.pv_w, L.pv_h, setting ? "✦" : "⚡", setting ? c::yellow : acc, picked->title,
                                 picked->about.empty() ? picked->detail : picked->about, "↵", setting ? "set it" : "do it", Target{Hit::found, f});
                } else if (!v.input.empty()) {
                    preview_card(cv, L.pv_x, L.pv_y, L.pv_w, L.pv_h, "＋", c::green, "New window “" + std::string(v.input) + "”",
                                 "Nothing here is called that. ↵ opens a new window by that name, one tab, in this folder.", "↵",
                                 "open it");
                }
            } else {
                cv.hit_rect(L.pv_x, L.pv_y + 1, L.pv_w, L.pv_h - 1, Target{Hit::preview, show});  // (a window's cards hit over it)
                paint_preview(cv, L, ws, items, show, v.now_ms);
            }
        }
    }
    return cv;
}

}  // namespace zero::ui
