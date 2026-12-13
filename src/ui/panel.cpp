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
    if (full_preview) return std::max(8, program_rows - 1);
    const int list = items + 1;  // and the "new window" row
    const int inner_w = width - 2;
    int want = list + 3;         // borders and the footer
    if (inner_w >= kSideBySide) want = std::max(list, 14) + 3;            // room for a real preview
    else want = list + 1 + 10 + 3;                                          // list, separator, preview
    const int cap = std::max(8, program_rows * 65 / 100);
    return std::clamp(want, 8, std::max(1, std::min(cap, program_rows)));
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

const proto::ScreenShot* shell_screen(const proto::Windows& ws, std::uint32_t id) {
    const proto::ScreenShot* shot = nullptr;
    for (const auto& w : ws.list) {
        for (const auto& b : w.buffers)
            if (b.id == id) shot = &b.screen;
        for (const auto& t : w.tabs)
            if (t.id == id && t.panes <= 1) shot = &t.screen;  // the watched tab updates incrementally
    }
    return shot;
}

namespace {
/// The shell list already names the selection and its process/folder; this
/// pane is only its live screen, with every row available to the preview.
void paint_shell_preview(Canvas& cv, const PanelLayout& L, const proto::Windows& ws, const Found& f,
                        const proto::ScreenShot* here = nullptr, std::uint32_t here_shell = 0) {
    const int x0 = L.pv_x, y0 = L.pv_y, pw = L.pv_w, ph = L.pv_h;
    const auto id = static_cast<std::uint32_t>(f.target.index);
    const proto::ScreenShot* shot = shell_screen(ws, id);
    if ((!shot || shot->rows.empty()) && id == here_shell && here && !here->rows.empty()) shot = here;
    if (!shot || shot->rows.empty() || pw < 4 || ph <= 0) {
        if (ph > 0) cv.text(x0, y0, "…", Style{c::overlay0, c::base});
        return;
    }
    const int h = ph;
    proto::ScreenShot tail = *shot;
    int last = shot->cursor ? static_cast<int>(shot->cursor_row) : -1;
    for (int k = static_cast<int>(shot->rows.size()) - 1; k > last; --k) {
        bool any = false;
        for (const auto& run : shot->rows[static_cast<std::size_t>(k)])
            if (run.text.find_first_not_of(' ') != std::string::npos || run.bg != proto::kDefaultColor) any = true;
        if (any) last = k;
    }
    // a log reads from its newest line up; a full-screen program (vim, htop)
    // from its top, the way it's laid out
    const bool whole_screen = last + 1 >= static_cast<int>(shot->rows.size()) - 1 && static_cast<int>(shot->cursor_row) < h;
    const int first = whole_screen ? 0 : std::max(0, last + 1 - h);
    tail.rows.assign(shot->rows.begin() + first, shot->rows.begin() + std::max(first, last + 1));
    tail.cursor_row = static_cast<std::uint16_t>(std::max(0, static_cast<int>(shot->cursor_row) - first));
    tail.cursor = shot->cursor && static_cast<int>(shot->cursor_row) >= first;
    Canvas inner(pw, h, Style{proto::kDefaultColor, proto::kDefaultColor});
    paint_screen(inner, tail, pw, h);
    cv.blit(inner, x0, y0);
}
}  // namespace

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


void paint_preview(Canvas& cv, const PanelLayout& L, const proto::Windows& ws, const std::vector<Item>& items, int show,
                   std::int64_t now_ms) {
    const int n = static_cast<int>(items.size());
    const int x0 = L.pv_x, y0 = L.pv_y, pw = L.pv_w, ph = L.pv_h;
    if (show < 0 || show >= n) {  // the "new window" row
        cv.text(x0, y0, "a new window", Style{c::text, c::base, true});
        cv.text(x0, y0 + 1, "one tab, in this directory; it keeps running", Style{c::overlay1, c::base}, {}, x0 + pw);
        cv.text(x0, y0 + 2, "when you leave. open it with a click or `zero <name>`", Style{c::overlay0, c::base}, {}, x0 + pw);
        return;
    }
    const Item it = items[static_cast<std::size_t>(show)];
    const auto& w = ws.list[static_cast<std::size_t>(it.window)];
    if (it.is_frame() || it.is_shell()) {  // a frame, or a hidden shell: that shell, live
        Found f;
        f.kind = Found::Kind::buffer;
        std::uint32_t id = 0;
        if (it.is_shell()) {
            const auto& b = w.buffers[static_cast<std::size_t>(it.shell)];
            id = b.id, f.title = b.label, f.detail = b.running ? "hidden · ● running" : "hidden";
        } else {
            const auto& tb = w.tabs[static_cast<std::size_t>(it.tab)];
            id = tb.frames[static_cast<std::size_t>(it.frame)];
            f.title = "shell";
            for (const auto& x : w.tabs)
                if (x.id == id) f.title = x.label;
            for (const auto& b : w.buffers)  // (its own name: a tab's label may speak for another shell)
                if (b.id == id) f.title = b.label;
            f.detail = "frame " + std::to_string(it.frame + 1) + " of tab " + std::to_string(it.tab + 1) + (it.frame == tb.focus_frame ? " · has the keys" : "");
        }
        f.target = {Hit::buffer, static_cast<int>(id)};
        paint_shell_preview(cv, L, ws, f);
        return;
    }
    const proto::TabInfo* t = nullptr;  // a window previews the tab it shows
    if (it.tab >= 0) t = &w.tabs[static_cast<std::size_t>(it.tab)];
    else
        for (const auto& x : w.tabs)
            if (x.id == w.active) t = &x;
    if (!t && !w.tabs.empty()) t = &w.tabs.front();
    if (!t) return;
    if (it.is_window() && w.tabs.size() > 1 && pw >= 20 && ph >= 6) {  // a window: all its tabs, as cards
        int x = cv.text(x0, y0, w.name, Style{c::lavender, c::base, true}, {}, x0 + pw);
        cv.text(x, y0, "  " + std::to_string(w.tabs.size()) + " tabs · click one to open it", Style{c::overlay0, c::base}, {}, x0 + pw);
        std::vector<int> item_of(w.tabs.size(), show);
        for (int i = 0; i < n; ++i)
            if (items[static_cast<std::size_t>(i)].window == it.window && items[static_cast<std::size_t>(i)].is_tab())
                item_of[static_cast<std::size_t>(items[static_cast<std::size_t>(i)].tab)] = i;
        tab_grid(cv, w, item_of, x0, y0 + 2, pw, ph - 2, g_hover, now_ms, false, 0, nullptr);
        return;
    }
    const auto& shot = t->screen;

    // A compact version of the same identity pill used at full preview size.
    tab_pill(cv, x0, y0, pw, w, *t, now_ms, 0, 0);

    // the screen well: use the same terminal-cell painter as fullscreen and cards
    const int sy = y0 + 1, sh = ph - 1;
    if (sh <= 0) return;
    Canvas screen(pw, sh, Style{proto::kDefaultColor, proto::kDefaultColor});
    paint_screen(screen, shot, pw, sh);
    if (shot.rows.empty()) screen.text(2, 1, "…", Style{c::overlay0, proto::kDefaultColor});
    cv.blit(screen, x0, sy);
}

namespace {
Element input_row(int list_w, std::string_view glyph, std::uint32_t accent, std::string_view input, std::string_view hint,
                  int indent = 0) {
    std::vector<Element> k;
    k.push_back(span("▌", ink(accent, c::surface0)));
    k.push_back(span(std::string(static_cast<std::size_t>(indent), ' ') + " " + std::string(glyph) + " ", ink(accent, c::surface0, true)));
    k.push_back(span(fit(input, list_w - 8 - indent - text_width(hint)), ink(c::text, c::surface0, true), Target{Hit::input, -1}));
    k.push_back(span("▏", ink(acc, c::surface0)));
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
    const std::vector<Item> items = panel_items(ws, v.pick_buffers ? v.current_window : 0);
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
    const bool preview_above = v.pick_buffers || v.mode == PanelMode::list;
    const int layout_items =
        search ? std::max(nfound, 1) : n + ((v.mode == PanelMode::list && !v.pick_buffers) ? 1 : 0);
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
                    lrows.push_back(cell_box(list_w, c::base, {span(v.pick_buffers ? "   no shell matches" : "   nothing matches — ↵ makes a window called that", ink(c::overlay0, c::base))}));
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
                case Found::Kind::buffer: glyph = "◫", gc = c::green; break;
            }
            if (!f.glyph.empty()) glyph = f.glyph.c_str(), gc = f.glyph == "○" ? c::overlay1 : c::green;
            std::vector<Element> k;
            k.push_back(span(sel ? "▌" : " ", ink(acc, rb)));
            k.push_back(span(std::string(" ") + glyph + " ", ink(gc, rb, true)));
            const bool shell_row = v.pick_buffers && f.kind == Found::Kind::buffer;
            const int data_w = std::max(0, list_w - 4);  // the selection mark and shell glyph
            int title_w = list_w - 6, process_w = 0, folder_w = 0, status_w = 0, home_w = 0, place_w = 0, created_w = 0;
            if (shell_row && list_w >= 80) {
                title_w = std::clamp(list_w / 7, 10, 20);
                process_w = std::clamp(list_w / 6, 10, 22);
                status_w = std::clamp(list_w / 9, 8, 14);
                home_w = std::clamp(list_w / 9, 8, 16);
                created_w = 8;
                folder_w = std::max(0, data_w - title_w - process_w - status_w - home_w - created_w - 5);
            } else if (shell_row && list_w >= 60) {
                title_w = std::clamp(list_w / 7, 10, 16);
                process_w = std::clamp(list_w / 6, 10, 16);
                place_w = std::clamp(list_w / 6, 10, 18);
                created_w = 8;
                folder_w = std::max(0, data_w - title_w - process_w - place_w - created_w - 4);
            } else if (shell_row) {  // the narrow row gives the selected shell's details the space
                const int usable = std::max(0, data_w - 3);
                title_w = usable / 4;
                process_w = usable / 4;
                place_w = usable / 4;
                folder_w = usable - title_w - process_w - place_w;
            }
            const int detail_w = shell_row ? 0 : std::min(text_width(f.detail), std::max(0, list_w / 2 - 2));
            if (!shell_row) title_w = list_w - 6 - detail_w - 2;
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
            if (shell_row) {
                k.push_back(cell_box(title_w, rb, std::move(title_parts)));
                k.push_back(span(" ", ink(c::text, rb)));
                k.push_back(cell_box(process_w, rb, {span(fit(f.shell.process, process_w), ink(f.glyph == "●" ? c::yellow : c::subtext0, rb))}));
                k.push_back(span(" ", ink(c::text, rb)));
                k.push_back(cell_box(folder_w, rb, {span(fit_path(f.shell.folder, folder_w), ink(c::blue, rb))}));
                k.push_back(span(" ", ink(c::text, rb)));
                const std::string created = created_label(f.shell.created_ms, v.now_ms);
                if (list_w >= 80) {
                    std::string status = f.shell.status;
                    if (status.starts_with("shown in ")) status = "in " + status.substr(9);
                    const std::uint32_t sc = f.shell.status == "here" ? c::green : c::overlay0;
                    k.push_back(cell_box(status_w, rb, {span(fit(status, status_w), ink(sc, rb))}));
                    k.push_back(span(" ", ink(c::text, rb)));
                    k.push_back(cell_box(home_w, rb, {span(fit(f.shell.home, home_w), ink(c::overlay0, rb))}));
                    k.push_back(span(" ", ink(c::text, rb)));
                    k.push_back(cell_box(created_w, rb, {span(fit(created, created_w), ink(c::overlay0, rb))}));
                } else if (list_w >= 60) {
                    const std::string place = f.shell.home.empty() ? f.shell.status : f.shell.status + " · " + f.shell.home;
                    k.push_back(cell_box(place_w, rb, {span(fit(place, place_w), ink(c::overlay0, rb))}));
                    k.push_back(span(" ", ink(c::text, rb)));
                    k.push_back(cell_box(created_w, rb, {span(fit(created, created_w), ink(c::overlay0, rb))}));
                } else {
                    const std::string where = f.shell.home.empty() ? f.shell.status : f.shell.home;
                    const std::string place = created.empty() ? where : created + " · " + where;
                    k.push_back(cell_box(place_w, rb, {span(fit(place, place_w), ink(c::overlay0, rb))}));
                }
            } else {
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
        const int name_w = std::clamp(list_w / 5, list_w < 50 ? 6 : 8, 18), act_w = std::clamp(list_w / 4, 8, 26), age_w = 5;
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
            if (i == n && v.pick_buffers) {  // (showing a shell here: no new window to make)
                lrows.push_back(cell_box(list_w, c::base, {}));
                continue;
            }
            if (i == n) {  // "＋ New window" (or its name field)
                const Target t{Hit::new_row, -1};
                if (v.mode == PanelMode::input_new) {
                    lrows.push_back(input_row(list_w, "＋", c::green, v.input, "name it, or just ↵   esc cancel "));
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
            const std::uint32_t rb = sel ? c::surface0 : hv ? c::mantle : c::base;
            // a shell, as this window knows it: its name, and whether it's busy
            const auto shell_named = [&](std::uint32_t id, bool& running) -> std::string {
                for (const auto& b : w.buffers)
                    if (b.id == id) return running = b.running, b.label;
                for (const auto& x : w.tabs)
                    if (x.id == id) return running = x.running, x.label;
                return "shell";
            };
            // ✕ on a frame / a hidden shell, asked: what would end, and the choices
            const auto shell_confirm = [&](const std::string& what, bool can_keep) {
                const Target yes{Hit::confirm_yes, i}, kp{Hit::confirm_keep, i}, no{Hit::confirm_no, i};
                k.push_back(span("▌", ink(c::red, c::surface0)));
                k.push_back(span(" End ", ink(c::red, c::surface0, true)));
                k.push_back(span(fit(what, name_w + 8), ink(c::text, c::surface0, true)));
                k.push_back(span("?  ", ink(c::red, c::surface0, true)));
                k.push_back(button("End it", c::red, yes, hov(yes)));
                k.push_back(span(" ", ink(c::text, c::surface0)));
                if (can_keep) {
                    k.push_back(button("Keep running", c::green, kp, hov(kp)));
                    k.push_back(span(" ", ink(c::text, c::surface0)));
                }
                k.push_back(button("Cancel", c::text, no, hov(no)));
                k.push_back(spacer(c::surface0));
                lrows.push_back(cell_box(list_w, c::surface0, std::move(k)));
            };
            // the end of a frame / shell row: "here" (pick mode), else its ✕ when hovered or selected
            const auto row_end = [&](std::uint32_t id) {
                if (v.pick_buffers) {
                    k.push_back(span(id == v.here_shell ? " here " : "      ", ink(c::overlay0, rb)));
                    return;
                }
                if (this_window && (sel || hv)) k.push_back(span(" ✕ ", ink(hov(cl) ? c::crust : c::red, hov(cl) ? c::red : rb, true), cl));
                else k.push_back(span("   ", ink(c::text, rb)));
                k.push_back(span(" ", ink(c::text, rb)));
            };
            // the tree goes on past a tab while the window has more rows (tabs, or
            // its hidden shells, listed last): the connectors say what's under what
            const auto more_after = [&](int from) {
                for (int j = from + 1; j < n; ++j) {
                    const Item& o = items[static_cast<std::size_t>(j)];
                    if (o.window != it.window) return false;
                    if (o.is_tab() || o.is_shell()) return true;
                }
                return false;
            };
            if (it.is_frame()) {  // a frame of a split tab: the shell it shows
                const auto& tb = w.tabs[static_cast<std::size_t>(it.tab)];
                const bool last = it.frame + 1 == static_cast<int>(tb.frames.size());
                const bool keys_here = it.frame == tb.focus_frame;
                bool running = false;
                const std::string name = shell_named(tb.frames[static_cast<std::size_t>(it.frame)], running);
                int views = 0, twin = 0;  // frames showing this shell; the first other one
                for (std::size_t f = 0; f < tb.frames.size(); ++f)
                    if (tb.frames[f] == tb.frames[static_cast<std::size_t>(it.frame)]) {
                        ++views;
                        if (!twin && static_cast<int>(f) != it.frame) twin = static_cast<int>(f) + 1;
                    }
                if (v.mode == PanelMode::confirm_close && v.target == i) {
                    shell_confirm(name, true);
                    continue;
                }
                // under its tab: "frame 2  tests" -- the word says what the row is
                int tab_row = i;
                while (tab_row > 0 && !items[static_cast<std::size_t>(tab_row)].is_tab()) --tab_row;
                k.push_back(span(sel ? "▌" : " ", ink(acc, rb)));
                k.push_back(span(more_after(tab_row) ? "   │   " : "       ", ink(c::surface2, rb)));
                k.push_back(span(last ? "╰ " : "├ ", ink(c::surface2, rb)));
                k.push_back(span("frame " + std::to_string(it.frame + 1) + "  ", ink(keys_here ? acc : c::overlay1, rb, keys_here)));
                k.push_back(span(fit(name, name_w), ink(keys_here ? c::text : c::subtext1, rb, keys_here)));
                std::string note = running ? "  ● running" : "";
                if (views > 1) note += "  · same shell as frame " + std::to_string(twin);
                if (keys_here) note += "  · has the keys";
                k.push_back(span(fit(note, std::max(0, list_w - name_w - 26)), ink(running ? c::green : c::overlay0, rb)));
                k.push_back(spacer(rb));
                row_end(tb.frames[static_cast<std::size_t>(it.frame)]);
                lrows.push_back(cell_box(list_w, rb, std::move(k), t));
                continue;
            }
            if (it.is_shell()) {  // a hidden shell: running, in no frame -- ↵ shows it here
                const auto& b = w.buffers[static_cast<std::size_t>(it.shell)];
                if (v.mode == PanelMode::confirm_close && v.target == i) {
                    shell_confirm(b.label, false);
                    continue;
                }
                // in the window's tree, after its tabs, in the tabs' columns:
                // "○  zero   hidden shell   ~/Projects/zero   30s" -- no number (it's
                // not a tab), a hollow mark (no frame shows it), and its kind
                k.push_back(span(sel ? "▌" : " ", ink(acc, rb)));
                k.push_back(span(more_after(i) ? "   ├ " : "   ╰ ", ink(c::surface2, rb)));
                k.push_back(span("○ ", ink(c::yellow, rb, true)));
                k.push_back(cell_box(name_w + 1, rb, {span(fit(b.label, name_w), ink(c::subtext1, rb))}));
                const std::string kind = b.running ? "● hidden shell, running" : "hidden shell";
                k.push_back(cell_box(act_w + 1, rb, {span(fit(kind, act_w), ink(c::yellow, rb))}));
                const int cwd_w = std::max(0, list_w - (7 + 3 + name_w + 1 + act_w + 1) - 2 - 5 - 1 - created_w - created_gap - 7);
                if (cwd_w >= 8) k.push_back(cell_box(cwd_w + 2, rb, {span(fit_path(pretty_cwd(b.cwd), cwd_w), ink(c::blue, rb))}));
                k.push_back(cell_box(5, rb, {spacer(rb), span(created_w ? ago(b.active_ms, v.now_ms) : compact_created(b.created_ms, v.now_ms), ink(c::overlay0, rb))}));
                if (created_w) {
                    k.push_back(span(" ", ink(c::text, rb)));
                    k.push_back(cell_box(created_w, rb, {span(created_label(b.created_ms, v.now_ms), ink(c::overlay0, rb))}));
                }
                k.push_back(spacer(rb));
                row_end(b.id);
                lrows.push_back(cell_box(list_w, rb, std::move(k), t));
                continue;
            }
            const bool is_tab = it.tab >= 0;
            const proto::TabInfo* tab = is_tab ? &w.tabs[static_cast<std::size_t>(it.tab)] : nullptr;
            const std::string what = is_tab ? "tab " + tab->label : "window " + w.name;
            const int indent = is_tab ? 3 : 0;

            if (v.mode == PanelMode::confirm_close && v.target == i) {
                const Target yes{Hit::confirm_yes, i}, no{Hit::confirm_no, i};
                k.push_back(span("▌", ink(c::red, c::surface0)));
                k.push_back(span(std::string(static_cast<std::size_t>(indent), ' ') + " Close ", ink(c::red, c::surface0, true)));
                k.push_back(span(fit(what, name_w + 8), ink(c::text, c::surface0, true)));
                if (!is_tab && w.tabs.size() > 1)
                    k.push_back(span(" and its " + std::to_string(w.tabs.size()) + " tabs", ink(c::subtext0, c::surface0)));
                k.push_back(span("?  ", ink(c::red, c::surface0, true)));
                k.push_back(button("Close", c::red, yes, hov(yes)));
                k.push_back(span(" ", ink(c::text, c::surface0)));
                if (is_tab && tab->ends > 0 && w.tabs.size() > 1) {
                    const Target kp{Hit::confirm_keep, i};
                    k.push_back(button("Keep running", c::green, kp, hov(kp)));
                    k.push_back(span(" ", ink(c::text, c::surface0)));
                }
                k.push_back(button(is_tab ? "Cancel" : "Keep", c::text, no, hov(no)));
                k.push_back(spacer(c::surface0));
                lrows.push_back(cell_box(list_w, c::surface0, std::move(k)));
                continue;
            }
            if (v.mode == PanelMode::input_rename && v.target == i) {
                lrows.push_back(input_row(list_w, "✎", c::blue, v.input, is_tab ? "empty: automatic   ↵ esc " : "↵ save  esc cancel ", indent));
                continue;
            }

            const bool tools = sel || hv;
            const int tools_w = 7;  // always reserved: hovering doesn't shift the columns
            k.push_back(span(sel ? "▌" : " ", ink(acc, rb)));
            if (!is_tab) {
                // a window: ▣ when it's this terminal's, ▢ otherwise
                const bool shown = w.clients > 0;
                k.push_back(span(" ", ink(c::text, rb)));
                k.push_back(span(this_window ? "▣" : "▢", ink(this_window ? c::green : shown ? c::teal : c::overlay1, rb, true)));
                k.push_back(span(" ", ink(c::text, rb)));
                k.push_back(span(fit(w.name, name_w), ink(this_window ? c::green : c::text, rb, true)));
                int hidden_n = 0;
                for (const auto& b : w.buffers) hidden_n += b.shown == 0;
                std::string info = "  window · " + std::to_string(w.tabs.size()) + (w.tabs.size() == 1 ? " tab" : " tabs");
                if (hidden_n) info += " · " + std::to_string(hidden_n) + (hidden_n == 1 ? " hidden shell" : " hidden shells");
                info += this_window ? " · this window" : shown ? " · open elsewhere" : "";
                k.push_back(span(fit(info, std::max(0, list_w - name_w - 6 - tools_w)), ink(c::overlay1, rb)));
                k.push_back(spacer(rb));
            } else {
                const bool last = !more_after(i);
                const bool cur = this_window && tab->id == v.current_tab;
                // when it's tight, the folder matters more than the status -- but a
                // folder cut to a few letters says nothing: then the status takes it
                bool show_act = list_w - (7 + 3 + name_w + 1 + act_w + 1) - 2 - age_w - 1 - created_w - created_gap - tools_w >= 12;
                int cwd_w = std::max(0, list_w - (7 + 3 + name_w + 1 + (show_act ? act_w + 1 : 0)) - 2 - age_w - 1 - created_w - created_gap - tools_w);
                int my_act_w = act_w;
                if (cwd_w < 8) {
                    show_act = true;
                    my_act_w = std::max(4, list_w - (7 + 3 + name_w + 1) - 1 - age_w - 1 - created_w - created_gap - tools_w);
                    cwd_w = -2;
                }
                // a running command: how long so far; otherwise when it last spoke
                const bool timing = tab->running && tab->started_ms > 0 && v.now_ms > tab->started_ms;
                const std::string age = timing ? took(v.now_ms - tab->started_ms) : ago(tab->active_ms, v.now_ms);
                k.push_back(span(last ? "   ╰ " : "   │ ", ink(c::surface2, rb)));
                k.push_back(span(std::to_string(it.tab + 1) + " ", ink(cur ? acc : c::overlay0, rb, true)));
                k.push_back(cell_box(name_w + 1, rb, {span(fit(tab->label, name_w), ink(cur ? c::green : c::text, rb, cur))}));
                if (show_act) {
                    const Status st = status_of(*tab);
                    k.push_back(cell_box(my_act_w + 1, rb,
                                         {span(st.glyph + " ", ink(st.fg, rb, true)),
                                          span(fit(st.text, my_act_w - text_width(st.glyph) - 1), ink(st.fg == c::overlay1 ? c::overlay1 : c::subtext1, rb))}));
                }
                if (cwd_w >= 0) {
                    // a tab named for its folder ("~", "zero"): the folder column
                    // would only say it again -- a quiet dot instead
                    const std::string cwd = pretty_cwd(tab->cwd);
                    const std::string_view trimmed = paths::trim_seps(cwd);
                    const std::size_t sep = paths::last_sep(trimmed);
                    const std::string_view leaf = sep == std::string_view::npos ? trimmed : trimmed.substr(sep + 1);
                    const bool same = cwd == tab->label || (!leaf.empty() && leaf == tab->label);
                    k.push_back(cell_box(cwd_w + 2, rb, {span(same ? std::string("·") : fit_path(cwd, cwd_w), ink(same ? c::surface2 : c::blue, rb))}));
                }
                k.push_back(cell_box(age_w, rb, {spacer(rb), span(created_w ? age : compact_created(tab->created_ms, v.now_ms), ink(timing ? c::yellow : c::overlay0, rb))}));
                if (created_w) {
                    k.push_back(span(" ", ink(c::text, rb)));
                    k.push_back(cell_box(created_w, rb, {span(created_label(tab->created_ms, v.now_ms), ink(c::overlay0, rb))}));
                }
                k.push_back(spacer(rb));
            }
            if (v.pick_buffers) {  // ⌃B b: no ✎ ✕ here -- "here" on the shell this frame shows
                const bool here_tab = is_tab && (tab->focus_shell ? tab->focus_shell : tab->id) == v.here_shell;
                k.push_back(span(here_tab ? " here " : "      ", ink(c::overlay0, rb)));
            } else if (tools) {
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
        const bool keys_open = v.mode == PanelMode::keys, set_open = v.mode == PanelMode::settings;
        // (symbols every coding font has, one cell each: no fallback font, no gaps)
        // each button says its key first: what you can click, you can type
        const B buttons[] = {{"c Tab", "c Tab", "c", Hit::btn_new, c::green},
                             {"w Window", "w Win", "w", Hit::btn_window, c::teal},
                             {"r Rename", "r Name", "r", Hit::btn_rename, c::blue},
                             {"d Detach", "d Detach", "d", Hit::btn_detach, c::peach},
                             {keys_open ? "? Windows" : "? Keys", keys_open ? "? List" : "? Keys", "?", Hit::btn_keys, c::lavender},
                             {set_open ? "o Windows" : "o Settings", set_open ? "o List" : "o Set", "o", Hit::btn_settings, c::yellow}};
        const auto width_of = [&](auto pick) {
            int w = 0;
            for (const auto& b : buttons) w += text_width(pick(b)) + 3;
            return w;
        };
        const auto full = [](const B& b) -> const std::string& { return b.label; };
        const auto mid = [](const B& b) -> const std::string& { return b.mid; };
        // the keys for what's selected, as chips: "↵ open  x close".
        // Always shown (they're how you use the panel); the buttons take what's left
        using KeyHint = std::pair<std::string, std::string>;  // key, what it does
        const Item* sel_it = !search && v.selected >= 0 && v.selected < n ? &items[static_cast<std::size_t>(v.selected)] : nullptr;
        const bool mine = sel_it && sel_it->window >= 0 && ws.list[static_cast<std::size_t>(sel_it->window)].id == v.current_window;
        std::vector<KeyHint> hints;
        if (v.mode == PanelMode::keys) hints = {{"esc", "back"}};
        else if (search && v.pick_buffers) hints = {{"↑↓", "pick"}, {"↵", "show here"}, {"⌃V", "beside"}, {"⌃S", "below"}, {"esc", "close"}};
        else if (search) hints = {{"↑↓", "pick"}, {"↵", "go"}, {"esc", "back"}};
        else if (v.mode == PanelMode::settings) hints = {{"↑↓", "setting"}, {"←→", "change"}, {"⇥", "section"}, {"⌫", "default"}, {"esc", "back"}};
        else if (sel_it && sel_it->is_frame())
            hints = mine ? std::vector<KeyHint>{{"↵", "go to frame"}, {"⌃V", "beside"}, {"x", "close frame"}, {"esc", "close"}}
                         : std::vector<KeyHint>{{"↵", "go to frame"}, {"esc", "close"}};
        else if (sel_it && sel_it->is_shell())
            hints = mine ? std::vector<KeyHint>{{"↵", "show here"}, {"⌃V", "beside"}, {"x", "end shell"}, {"esc", "close"}}
                         : std::vector<KeyHint>{{"↵", "show here"}, {"esc", "close"}};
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
        // The buttons keep a word each ("c Tab  w Win…") where the panel is
        // wide enough for them and ↵/esc: bare letters say nothing. The keys
        // in between (x, /) are the ones that give way.
        const int action_floor = v.pick_buffers ? 0
                                 : inner_w >= width_of(mid) + 30 ? width_of(mid) : 0;
        const auto crowded = [&] {
            return hints_w(words) > inner_w - 4 || (action_floor > 0 && inner_w - hints_w(words) - 2 < action_floor);
        };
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
        const int tier = width_of(full) <= room ? 0 : width_of(mid) <= room ? 1 : 2;
        // bare letters -- "c   w" -- say nothing, and the keys say it better
        const bool show_buttons = !v.pick_buffers && tier < 2;
        int used = 0;
        for (const auto& b : buttons) {
            if (!show_buttons) break;  // (showing a shell here: the keys are what matter)
            const Target t{b.h, -1};
            const std::string& label = tier == 0 ? b.label : tier == 1 ? b.mid : b.icon;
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
                 : v.pick_buffers                ? " shells "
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
                if (v.input.empty() && v.pick_buffers)  // what it's for, until you type
                    cv.text(x + 1, 0, "show shell here", Style{c::overlay0, fb}, st, fx0 + field_w - 1);
            } else {
                cv.text(x, 0, v.pick_buffers ? "show shell here" : "find anything", Style{c::overlay0, fb}, st, fx0 + field_w - 3);
                cv.text(fx0 + field_w - 2, 0, "/", Style{c::overlay1, fb, true}, st);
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
        // scroll hints on the list's right edge
        {
            const int total = search ? nfound : n + 1;
            if (v.scroll > 0) cv.text(list_w - 1, 1, "▲", Style{c::overlay0, c::base});
            if (v.scroll + L.list_rows < total) cv.text(list_w - 1, L.list_rows, "▼", Style{c::overlay0, c::base});
        }
        if (L.pv_w > 0) {
            // the separator, then the live screen of what's selected
            if (L.stacked) {
                const int separator = L.preview_above ? L.pv_y + L.pv_h : L.pv_y - 1;
                for (int x = 1; x < W - 1; ++x) cv.text(x, separator, "─", Style{c::surface0, c::base});
            } else
                for (int y = 1; y < H - 2; ++y) cv.text(1 + list_w, y, "│", Style{c::surface0, c::base});
            if (search && show == -2 && picked && picked->kind == Found::Kind::buffer) {
                paint_shell_preview(cv, L, ws, *picked, v.here, v.here_shell);
            } else if (search && show == -2) {
                // an action or a setting: say what ↵ will do
                if (picked) {
                    cv.text(L.pv_x, L.pv_y, picked->title, Style{c::lavender, c::base, true}, {}, L.pv_x + L.pv_w);
                    // what it does, wrapped to the box
                    std::string about = picked->about.empty() ? picked->detail : picked->about;
                    int y = L.pv_y + 2;
                    while (!about.empty() && y < L.pv_y + L.pv_h - 2) {
                        std::string line = fit(about, L.pv_w);
                        if (text_width(about) > L.pv_w) {
                            line = line.substr(0, line.size() - 3);  // drop the ellipsis
                            if (const auto sp = line.rfind(' '); sp != line.npos && sp > 8) line.resize(sp);
                        }
                        cv.text(L.pv_x, y++, line, Style{c::subtext0, c::base}, {}, L.pv_x + L.pv_w);
                        about.erase(0, line.size());
                        while (!about.empty() && about.front() == ' ') about.erase(0, 1);
                    }
                    cv.text(L.pv_x, y + 1, "↵  to do it", Style{c::overlay0, c::base}, {}, L.pv_x + L.pv_w);
                } else if (!v.input.empty()) {
                    cv.text(L.pv_x, L.pv_y, "＋ a new window named “" + std::string(v.input) + "”", Style{c::green, c::base, true}, {},
                            L.pv_x + L.pv_w);
                    cv.text(L.pv_x, L.pv_y + 2, "↵  to open it", Style{c::overlay0, c::base}, {}, L.pv_x + L.pv_w);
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
