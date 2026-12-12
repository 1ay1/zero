// The menu's pages besides the lists: keys & mouse (zero's splash), themes,
// settings -- and the buttons every page of the menu uses.

#include "view_common.hpp"

namespace zero::ui::detail {

/// The menu's own buttons, one look for all: the symbol in the accent, the
/// words quiet, the accent filling it under the pointer. (Colour is kept
/// for meaning -- red for a destructive confirm -- not to tell buttons apart.)
Element foot_button(const std::string& label, Target t, bool hovered) {
    const std::uint32_t bg = hovered ? acc : c::surface0;
    std::size_t sp = label.find(' ');
    if (sp == std::string::npos) sp = label.size();
    std::vector<Element> kids;
    kids.push_back(span(" " + label.substr(0, sp), ink(hovered ? c::crust : acc, bg, true)));
    if (sp < label.size()) kids.push_back(span(label.substr(sp), ink(hovered ? c::crust : c::subtext1, bg, hovered)));
    kids.push_back(span(" ", ink(c::text, bg)));
    Element e = hstack().bg(col(bg))(std::move(kids));
    return (std::move(e) | m::dsl::hit(hid(t))).build();
}

Element button(std::string label, std::uint32_t accent, Target t, bool hovered) {
    return span(" " + std::move(label) + " ", ink(hovered ? c::crust : accent, hovered ? accent : c::surface0, true), t);
}

// ── keys & mouse: zero's splash ───────────────────────────────────────────────────
//
//          ████████████    ████████████    ██████████      ████████
//          ...  the website's pixel ZERO, in the accent's sheen, light passing over it
//             terminal tabs that survive · scrollback that stays yours
//
//   tabs ──────────────   panes ─────────────   windows ───────────
//    c  new tab         |  split right      s  every window
//    n  next            -  split below      /  find anything
//
//   mouse ────────────────────────────────────────────────────────
//    click  a tab to switch · + for a new tab · the window chip for every window
//
// The logo is painted onto the canvas afterwards (paint_logo): the element
// only keeps its rows free.

// The website's pixel face: 6 x 7 a letter, 2 apart.
constexpr std::string_view kLogoFace[4][7] = {
    {"######", "     #", "    # ", "   #  ", "  #   ", " #    ", "######"},
    {"######", "#     ", "#     ", "##### ", "#     ", "#     ", "######"},
    {"##### ", "#    #", "#    #", "##### ", "#  #  ", "#   # ", "#    #"},
    {" #### ", "#    #", "#    #", "#    #", "#    #", "#    #", " #### "},
};
constexpr int kLogoPx = 30;  // pixel columns: 4 letters of 6, 3 gaps of 2
namespace {
bool logo_px(int px, int py) {
    if (px < 0 || py < 0 || py >= 7 || px >= kLogoPx) return false;
    const int letter = px / 8, x = px % 8;
    return x < 6 && kLogoFace[letter][py][static_cast<std::size_t>(x)] == '#';
}
}  // namespace

KeysPlan keys_plan(int inner_w, int rows) {
    KeysPlan p;
    p.ncols = inner_w >= 76 ? 3 : inner_w >= 50 ? 2 : 1;
    const int keys_rows = p.ncols == 3 ? 8 : p.ncols == 2 ? 13 : 22;  // the tallest column
    // The mouse section is real help (its heading, a gap and five lines);
    // the logo is only a welcome -- it takes rows the help doesn't need.
    const int mouse_rows = 7, spare = rows - keys_rows - mouse_rows;
    if (inner_w >= 2 * kLogoPx + 8 && spare >= 11) p.logo = 2, p.top = 11;
    else if (inner_w >= kLogoPx + 4 && spare >= 8) p.logo = 1, p.top = 8;
    return p;
}

/// The logo, centred in [x0, x0 + w), its top at y0. Each pixel column
/// takes the accent's sheen by where it is; `shine` (0..1, < 0 none) is a
/// band of light passing over it, left to right.
void paint_logo(Canvas& cv, int x0, int w, int y0, int size, float shine, std::uint32_t a1, std::uint32_t a2) {
    const int scale = size == 2 ? 2 : 1, lw = kLogoPx * scale;
    const int lx = x0 + std::max(0, (w - lw) / 2);
    const float band = shine < 0 ? -1e9f : -10.f + shine * (kLogoPx + 20.f);
    const auto face = [&](int px, int py) {
        const float t = static_cast<float>(px) / static_cast<float>(kLogoPx - 1);
        std::uint32_t col_ = mix(a1, a2, t);
        col_ = mix(col_, c::text, 0.18f * (1.f - static_cast<float>(py) / 6.f));  // lit from above
        const float d = std::abs(static_cast<float>(px) + static_cast<float>(py) * 0.6f - band);
        if (d < 4.f) col_ = mix(col_, 0xffffff, 0.75f * (1.f - d / 4.f));
        return col_;
    };
    if (size == 2) {
        for (int py = 0; py < 7; ++py)
            for (int px = 0; px < kLogoPx; ++px)
                if (logo_px(px, py))
                    for (int k = 0; k < 2; ++k) cv.put(lx + 2 * px + k, y0 + py, U'█', 1, Style{face(px, py), c::base});
        return;
    }
    // small: two pixel rows a cell, in half blocks
    for (int r = 0; r < 4; ++r)
        for (int px = 0; px < kLogoPx; ++px) {
            const bool top = logo_px(px, 2 * r), bot = logo_px(px, 2 * r + 1);
            if (!top && !bot) continue;
            const std::uint32_t f = face(px, 2 * r);
            if (top && bot) cv.put(lx + px, y0 + r, U'█', 1, Style{f, c::base});
            else cv.put(lx + px, y0 + r, top ? U'▀' : U'▄', 1, Style{f, c::base});
        }
}

Element keys_view(const PanelView& v, int inner_w, int rows) {
    const auto blank = [](int w, std::uint32_t bg) { return cell_box(w, bg, {span(" ", ink(bg, bg))}); };
    const KeysPlan plan = keys_plan(inner_w, rows);
    const std::string pk = prefix_label(v.prefix);
    const auto hov = [&](Target t) { return v.hover == t; };
    std::vector<Element> lines;
    for (int i = 0; i < plan.top; ++i) lines.push_back(spacer(c::base));  // the logo's rows (painted later)

    // the actions, by their names in keys.hpp, in three groups
    struct K { std::string key; std::string label; Target t; };
    std::vector<K> all;
    {
        int idx = 0;
        for (const auto& b : keys::bindings()) {
            const int action = idx++;
            all.push_back({std::string(1, b.keys[0]), std::string(b.name), Target{Hit::action, action}});
        }
    }
    const auto pick = [&](std::string_view name, std::string label) {
        for (const auto& k : all)
            if (k.label == name) return K{k.key, std::move(label), k.t};
        return K{"?", std::move(label), {}};
    };
    struct Group { std::string title; std::vector<K> keys; };
    const std::vector<Group> groups = {
        {"tabs", {pick("create", "new tab"), pick("next", "next"), pick("previous", "previous"), pick("last", "the last one"),
                  pick("rename", "rename"), pick("kill", "close"), K{"1-9", "go to tab n", {}}}},
        {"frames", {pick("split_right", "split right"), pick("split_down", "split below"), pick("zoom_frame", "zoom one"),
                    pick("buffers", "a shell here"), pick("next_buffer", "next shell"), pick("put_away", "new shell"),
                    pick("history", "search history")}},
        {"windows", {pick("switcher", "every window"), pick("find", "find anything"), pick("detach", "detach"),
                     pick("settings", "settings"), pick("help", "this screen"), K{pk, "send " + pk + " on", {}}}},
    };
    const int gap = 3, col_w = (inner_w - 3 - gap * (plan.ncols - 1)) / plan.ncols;
    const auto heading = [&](std::string_view t, int w) {
        return hstack().bg(col(c::base))(span(std::string(t) + " ", ink(acc, c::base, true)),
                                         span(rule(std::max(0, w - text_width(t) - 1)), ink(c::surface1, c::base)));
    };
    const auto key_row = [&](const K& k, int w) {
        const bool h = k.t.hit != Hit::none && hov(k.t);
        const int kw = 5;  // one width: the labels line up
        std::vector<Element> kids;
        const int lpad = (kw - text_width(k.key)) / 2;
        kids.push_back(cell_box(kw, h ? acc : c::surface0, {span(pad(std::string(static_cast<std::size_t>(lpad), ' ') + k.key, kw), ink(h ? c::crust : acc, h ? acc : c::surface0, true))}));
        kids.push_back(span("  " + fit(k.label, std::max(0, w - kw - 2)), ink(h ? c::text : c::subtext1, c::base)));
        kids.push_back(spacer(c::base));
        Element e = hstack().width(m::Dimension::fixed(w)).bg(col(c::base))(std::move(kids));
        if (k.t.hit == Hit::none) return e;
        return (std::move(e) | m::dsl::hit(hid(k.t))).build();
    };
    // groups into columns: one each, or the last two sharing one
    std::vector<std::vector<int>> cols_of = plan.ncols == 3 ? std::vector<std::vector<int>>{{0}, {1}, {2}}
                                         : plan.ncols == 2 ? std::vector<std::vector<int>>{{0}, {1, 2}}
                                                           : std::vector<std::vector<int>>{{0, 1, 2}};
    std::vector<Element> cols_;
    int tallest = 0;
    for (const auto& gs : cols_of) {
        std::vector<Element> col_rows;
        for (const int g : gs) {
            if (!col_rows.empty()) col_rows.push_back(blank(col_w, c::base));
            col_rows.push_back(heading(groups[static_cast<std::size_t>(g)].title, col_w));
            for (const auto& k : groups[static_cast<std::size_t>(g)].keys) col_rows.push_back(key_row(k, col_w));
        }
        tallest = std::max(tallest, static_cast<int>(col_rows.size()));
        cols_.push_back(vstack().width(m::Dimension::fixed(col_w)).bg(col(c::base))(std::move(col_rows)));
    }
    {
        std::vector<Element> row;
        row.push_back(span("   ", ink(c::text, c::base)));
        for (std::size_t i = 0; i < cols_.size(); ++i) {
            if (i) row.push_back(span(std::string(static_cast<std::size_t>(gap), ' '), ink(c::text, c::base)));
            row.push_back(std::move(cols_[i]));
        }
        row.push_back(spacer(c::base));
        lines.push_back(hstack().height(m::Dimension::fixed(tallest)).bg(col(c::base))(std::move(row)));
    }

    // the mouse, as much of it as fits
    const int used = plan.top + tallest;
    struct Ml { const char* what; std::string text; };
    const std::vector<Ml> mouse = {
        {"click", "a tab to switch · + for a new tab · the window chip for every window"},
        {"a tab", "drag to reorder · middle-click to close · double-click to rename"},
        {"wheel", "your terminal's own scrollback · over the bar: switch tabs"},
        {"select", "drag, 2× a word, 3× a line: copied · shift+drag: your terminal's"},
        {"frames", "click to type in one · 2× to zoom · drag a border to resize"},
        {"space", "in this menu: a tab at its real size, or a window's tabs as cards"},
    };
    if (const int room = rows - used - 2; room >= 1) {
        lines.push_back(blank(inner_w, c::base));
        lines.push_back(hstack().bg(col(c::base))(span("   ", ink(c::text, c::base)), heading("mouse", inner_w - 6), spacer(c::base)));
        for (int i = 0; i < std::min(room, static_cast<int>(mouse.size())); ++i)
            lines.push_back(hstack().bg(col(c::base))(span("   " + pad(mouse[static_cast<std::size_t>(i)].what, 8), ink(acc, c::base, true)),
                                                      span(fit(mouse[static_cast<std::size_t>(i)].text, std::max(0, inner_w - 13)), ink(c::subtext0, c::base)),
                                                      spacer(c::base)));
    }
    while (static_cast<int>(lines.size()) < rows) lines.push_back(spacer(c::base));
    return vstack().grow(1).bg(col(c::base))(std::move(lines));
}

// ── the theme gallery ──────────────────────────────────────────────────────
//
//  ⌕ gruv▏                         3 of 616 · ● 2 dark  ○ 1 light
//  ▌ Gruvbox Dark          ●  Aa ●●●●●●  ✓  │  Gruvbox Dark
//    Gruvbox Light         ○  Aa ●●●●●●     │  ~/src/zero  main ❯ git status
//                                              │  ...a shell session in its colours
//
// The whole of zero is already wearing the theme under the cursor (the
// client previews it live); the specimen shows what programs will look like
// in it -- the scheme's own terminal colours.

namespace {

/// The logo as rows of half-block cells (4 rows, 30 columns) for a layout
/// that wants Elements, not a canvas: `color(t)` gives the colour at t, 0..1
/// across it.
template <class F>
std::vector<Element> logo_rows(F color, std::uint32_t bg, int indent) {
    std::vector<Element> out;
    for (int r = 0; r < 4; ++r) {
        std::vector<Element> k;
        k.push_back(span(std::string(static_cast<std::size_t>(std::max(0, indent)), ' '), ink(bg, bg)));
        for (int px = 0; px < kLogoPx; ++px) {
            const bool top = logo_px(px, 2 * r), bot = logo_px(px, 2 * r + 1);
            const std::uint32_t f = color(static_cast<float>(px) / static_cast<float>(kLogoPx - 1));
            k.push_back(span(top && bot ? "█" : top ? "▀" : bot ? "▄" : " ", ink(f, bg)));
        }
        k.push_back(spacer(bg));
        out.push_back(hstack().bg(col(bg))(std::move(k)));
    }
    return out;
}

/// A short shell session in a scheme's own colours (`sw`: swatch_of).
std::vector<Element> specimen(const std::vector<std::uint32_t>& sw, const ThemeInfo& t, int w, int h) {
    const std::uint32_t bg = sw[0], fg = sw[1], red = sw[2], green = sw[3], yellow = sw[4], blue = sw[5], mag = sw[6], cyan = sw[7];
    const std::uint32_t dim = mix(bg, fg, 0.5f), faint = mix(bg, fg, 0.1f);
    std::vector<Element> out;
    const auto line = [&](std::vector<Element> k) {
        if (static_cast<int>(out.size()) >= h) return;
        k.insert(k.begin(), span(" ", ink(fg, bg)));
        k.push_back(spacer(bg));
        out.push_back(cell_box(w, bg, std::move(k)));
    };
    const auto prompt = [&](std::string cmd) {
        line({span("~/src/zero", ink(cyan, bg, true)), span("  main", ink(mag, bg)), span(" ❯ ", ink(green, bg, true)),
              span(std::move(cmd), ink(fg, bg))});
    };
    line({span(fit(t.name, w - 12), ink(fg, bg, true)), span(t.dark ? "  ● dark" : "  ○ light", ink(dim, bg))});
    if (h >= 20 && w >= kLogoPx + 4) {
        // zero's logo in this scheme: its blue, magenta and red, flowing --
        // what the theme does to colour, at a glance
        out.push_back(cell_box(w, bg, {}));
        const auto flow = [&](float t) { return t < 0.5f ? mix(blue, mag, t * 2.f) : mix(mag, red, (t - 0.5f) * 2.f); };
        for (auto& e : logo_rows(flow, bg, (w - kLogoPx) / 2)) out.push_back(cell_box(w, bg, {std::move(e)}));
        out.push_back(cell_box(w, bg, {}));
    }
    line({span(std::string(static_cast<std::size_t>(std::max(0, w - 3)), ' '), ink(fg, faint))});
    prompt("git status");
    line({span("On branch ", ink(fg, bg)), span("main", ink(green, bg, true))});
    line({span("  modified:   ", ink(red, bg)), span("src/ui/view.cpp", ink(red, bg))});
    line({span("  new file:   ", ink(green, bg)), span("src/ui/theme.cpp", ink(green, bg))});
    prompt("make -j");
    line({span("[ 42%] ", ink(blue, bg, true)), span("Building CXX object theme.cpp.o", ink(fg, bg))});
    line({span("view.cpp:812: ", ink(fg, bg, true)), span("warning: ", ink(yellow, bg, true)), span("unused 'n'", ink(fg, bg))});
    line({span("view.cpp:907: ", ink(fg, bg, true)), span("error: ", ink(red, bg, true)), span("expected ';'", ink(fg, bg))});
    prompt("ls");
    line({span("build/  ", ink(blue, bg, true)), span("src/  ", ink(blue, bg, true)), span("zero*  ", ink(green, bg, true)),
          span("README.md  ", ink(fg, bg)), span("link@ ", ink(cyan, bg))});
    if (static_cast<int>(out.size()) < h)
        out.push_back(cell_box(w, bg, {span(" ", ink(fg, bg)), span("~/src/zero", ink(cyan, bg, true)), span("  main", ink(mag, bg)),
                                       span(" ❯ ", ink(green, bg, true)), span(" ", ink(bg, fg)), spacer(bg)}));
    while (static_cast<int>(out.size()) < h) out.push_back(cell_box(w, bg, {}));
    return out;
}

}  // namespace

Element themes_view(const PanelView& v, int inner_w, int rows) {
    static const std::vector<int> none;
    const auto& list = v.themes ? *v.themes : none;
    const auto& all = themes();
    const int n = static_cast<int>(list.size());
    const bool side = inner_w >= 84;
    const int list_w = side ? std::clamp(inner_w * 9 / 20, 44, 58) : inner_w;
    const int pv_w = side ? inner_w - list_w - 1 : 0;
    const auto hov = [&](Target t) { return v.hover == t; };

    // the filter, and what it leaves
    std::vector<Element> lines;
    {
        int dark = 0;
        for (const int i : list) dark += all[static_cast<std::size_t>(i)].dark;
        std::vector<Element> k;
        k.push_back(span(" ⌕ ", ink(acc, c::surface0, true)));
        if (v.input.empty()) k.push_back(span("type to filter", ink(c::overlay0, c::surface0)));
        else k.push_back(span(fit(v.input, list_w - 8), ink(c::text, c::surface0, true)));
        k.push_back(span("▏", ink(acc, c::surface0)));
        k.push_back(spacer(c::surface0));
        const std::string count = std::to_string(n) + (v.input.empty() ? " themes" : " of " + std::to_string(all.size())) + " · ● " +
                                  std::to_string(dark) + " dark  ○ " + std::to_string(n - dark) + " light ";
        k.push_back(span(count, ink(c::overlay1, c::surface0)));
        lines.push_back(cell_box(inner_w, c::surface0, std::move(k)));
    }

    const int body_h = rows - 1;
    std::vector<Element> lrows;
    for (int r = 0; r < body_h; ++r) {
        const int i = v.scroll + r;
        if (i >= n) {
            if (i == 0) lrows.push_back(cell_box(list_w, c::base, {span("   no theme by that name", ink(c::overlay0, c::base))}));
            else lrows.push_back(cell_box(list_w, c::base, {}));
            continue;
        }
        const int ti = list[static_cast<std::size_t>(i)];
        const ThemeInfo& t = all[static_cast<std::size_t>(ti)];
        const Target tg{Hit::theme, i};
        const bool sel = i == v.selected, h = hov(tg);
        const std::uint32_t rb = sel ? c::surface0 : h ? c::mantle : c::base;
        const auto sw = swatch_of(ti);
        std::vector<Element> k;
        k.push_back(span(sel ? "▌" : " ", ink(acc, rb)));
        k.push_back(span(fit(t.name, list_w - 22), ink(sel ? c::text : c::subtext1, rb, sel)));
        k.push_back(spacer(rb));
        k.push_back(span(ti == v.theme_saved ? "✓ " : "  ", ink(c::green, rb, true)));
        k.push_back(span(t.dark ? "● " : "○ ", ink(t.dark ? c::overlay1 : c::yellow, rb)));
        k.push_back(span(" Aa ", ink(sw[1], sw[0], true)));
        for (std::size_t s = 2; s < 8; ++s) k.push_back(span("●", ink(sw[s], sw[0])));
        k.push_back(span(" ", ink(sw[1], sw[0])));
        k.push_back(span(" ", ink(c::text, rb)));
        lrows.push_back(cell_box(list_w, rb, std::move(k), tg));
    }
    Element list_col = vstack().width(m::Dimension::fixed(list_w)).bg(col(c::base))(std::move(lrows));
    if (!side) {
        lines.push_back(std::move(list_col));
        return vstack().grow(1).bg(col(c::base))(std::move(lines));
    }
    const int show = v.hover.hit == Hit::theme ? v.hover.index : v.selected;
    std::vector<Element> pv;
    if (show >= 0 && show < n) {
        const int ti = list[static_cast<std::size_t>(show)];
        pv = specimen(swatch_of(ti), all[static_cast<std::size_t>(ti)], pv_w - 2, body_h);
    }
    Element pv_col = vstack().width(m::Dimension::fixed(pv_w - 2)).bg(col(c::base))(std::move(pv));
    std::vector<Element> rule;
    for (int r = 0; r < body_h; ++r) rule.push_back(span("│ ", ink(c::surface1, c::base)));
    lines.push_back(hstack().bg(col(c::base))(std::move(list_col), vstack().width(m::Dimension::fixed(2))(std::move(rule)),
                                               std::move(pv_col), spacer(c::base)));
    return vstack().grow(1).bg(col(c::base))(std::move(lines));
}

// ── settings ────────────────────────────────────────────────────────────────────
//
//   ◆ General        │ ◉ Look · colours and motion
//  ▌◉ Look        ●1  │
//   ─ Bar            │ ▌ Theme                         ●  ↺ zero
//   ↕ Mouse         !  │     ‹ Gruvbox Dark ›  Aa ●●●●●●  12/616   ↵ gallery
//   ◫ Tabs           │     zero's colours: its own, or any of the 615 ...
//   ! Notify         │
//                     │   Accent
//                     │     [●] ●  ●  ●  ●  ●  ●  ●   mauve
//  ✓ ~/.config/zero/zero.vibe · read the moment you save it      ✎ Edit  e
//
// One section at a time, picked in the sidebar (narrow: a row of tabs).
// Each setting is a card: its name, its choices -- click one, or ←→ -- and
// what it does. A setting you've changed says so (●) with a ↺ to put the
// default back, and its section counts them.

/// `s` in lines of at most `w` cells, broken at spaces.
namespace {
std::vector<std::string> wrap(std::string_view s, int w) {
    std::vector<std::string> out;
    std::string line;
    std::size_t i = 0;
    while (i < s.size()) {
        std::size_t j = s.find(' ', i);
        if (j == s.npos) j = s.size();
        const std::string word(s.substr(i, j - i));
        if (!line.empty() && text_width(line) + 1 + text_width(word) > w) out.push_back(std::exchange(line, {}));
        line += (line.empty() ? "" : " ") + word;
        i = j + 1;
    }
    if (!line.empty()) out.push_back(line);
    for (auto& l : out) l = fit(l, w);
    return out;
}
}  // namespace

Element settings_view(const PanelView& v, int inner_w, int rows) {
    // (an empty box has no height: a blank row needs something in it)
    const auto blank = [](int w, std::uint32_t bg) { return cell_box(w, bg, {span(" ", ink(bg, bg))}); };
    static const std::vector<SettingRow> none_r;
    static const std::vector<SettingSection> none_s;
    const auto& rs = v.settings ? *v.settings : none_r;
    const auto& ss = v.sections ? *v.sections : none_s;
    const auto hov = [&](Target t) { return v.hover == t; };
    const int n = static_cast<int>(rs.size());
    const int selected = std::clamp(v.selected, 0, std::max(0, n - 1));
    const int cur_sec = n ? rs[static_cast<std::size_t>(selected)].sec : 0;
    const bool side = inner_w >= 72;
    const int side_w = side ? 25 : 0;
    const int page_w = inner_w - side_w - (side ? 1 : 0);
    const int body_h = rows - 1 - (side ? 0 : 1);  // (the last row: the file; narrow, the first: the sections)

    // ── the sections: a sidebar, or a row of tabs when narrow
    Element nav;
    {
        const auto badge = [&](std::size_t s) -> std::pair<std::string, std::uint32_t> {
            if (ss[s].key == "mouse" && v.native_state == 1) return {"!", c::yellow};  // something to set up there
            if (ss[s].changed) return {"●" + std::to_string(ss[s].changed), acc};
            return {"", c::text};
        };
        if (side) {
            std::vector<Element> col_;
            col_.push_back(blank(side_w, c::mantle));
            for (std::size_t s = 0; s < ss.size(); ++s) {
                const Target t{Hit::setting_section, static_cast<int>(s)};
                const bool on = static_cast<int>(s) == cur_sec, h = hov(t);
                const std::uint32_t bg = on ? c::surface0 : h ? c::base : c::mantle;
                const auto [b, bfg] = badge(s);
                col_.push_back(cell_box(side_w, bg,
                                        {span(on ? "▌" : " ", ink(acc, bg)), span(ss[s].icon + " ", ink(on ? acc : c::overlay1, bg, true)),
                                         span(fit(ss[s].title, side_w - 8), ink(on ? c::text : c::subtext0, bg, on)), spacer(bg),
                                         span(b + " ", ink(bfg, bg, true))},
                                        t));
            }
            while (static_cast<int>(col_.size()) < body_h) col_.push_back(blank(side_w, c::mantle));
            nav = vstack().width(m::Dimension::fixed(side_w)).bg(col(c::mantle))(std::move(col_));
        } else {
            // Names when they fit, icons when those fit, then a compact stepper.
            int full_need = 0, icon_need = 0;
            const auto icon_badge = [&](std::size_t s) {
                const auto b = badge(s).first;
                return b.substr(0, b.find_first_of("0123456789"));
            };
            for (std::size_t s = 0; s < ss.size(); ++s) {
                const auto b = badge(s).first;
                full_need += text_width(ss[s].short_title) + 3 + (b.empty() ? 0 : text_width(b) + 1);
                const auto ib = icon_badge(s);
                icon_need += text_width(ss[s].icon) + 2 + (ib.empty() ? 0 : text_width(ib) + 1);
            }
            const bool names = full_need <= inner_w;
            const bool icons = !names && icon_need <= inner_w;
            std::vector<Element> k;
            if (names || icons) {
                for (std::size_t s = 0; s < ss.size(); ++s) {
                    const Target t{Hit::setting_section, static_cast<int>(s)};
                    const bool on = static_cast<int>(s) == cur_sec, h = hov(t);
                    const auto b = badge(s);
                    const std::string label = icons ? ss[s].icon : ss[s].short_title;
                    k.push_back(span(" " + label + (b.first.empty() ? "" : " ") + " ",
                                     ink(on ? c::crust : h ? c::text : c::subtext0, on ? acc : h ? c::surface1 : c::mantle, on), t));
                    if (!b.first.empty()) k.push_back(span(icons ? icon_badge(s) : b.first,
                                                           ink(on ? c::crust : b.second, on ? acc : c::mantle, true), t));
                    if (names) k.push_back(span(" ", ink(c::text, c::mantle)));
                }
            } else {
                bool previous = cur_sec > 0, next = cur_sec + 1 < static_cast<int>(ss.size());
                if (inner_w < 3 && previous && next) previous = false;  // leave a cell for the current section
                const int center_w = std::max(0, inner_w - static_cast<int>(previous) - static_cast<int>(next));
                if (previous) k.push_back(span("‹", ink(c::overlay1, c::mantle, true),
                                               {Hit::setting_section, cur_sec - 1}));
                std::string current = ss[static_cast<std::size_t>(cur_sec)].icon + " " +
                                      ss[static_cast<std::size_t>(cur_sec)].short_title;
                const auto b = badge(static_cast<std::size_t>(cur_sec)).first;
                if (!b.empty()) current += " " + b;
                if (center_w > 0)
                    k.push_back(span(fit(current, center_w), ink(c::text, c::surface0, true),
                                     {Hit::setting_section, cur_sec}));
                if (next) k.push_back(span("›", ink(c::overlay1, c::mantle, true),
                                           {Hit::setting_section, cur_sec + 1}));
            }
            nav = cell_box(inner_w, c::mantle, std::move(k));
        }
    }

    // ── the page: the section's settings, as cards
    std::vector<std::vector<Element>> cards;  // each: its rows
    std::vector<int> card_of;                 // setting index per card
    std::vector<Element> head;
    const int pad = 2, inner = page_w - pad - 1;
    if (cur_sec < static_cast<int>(ss.size())) {
        const auto& sec = ss[static_cast<std::size_t>(cur_sec)];
        head.push_back(cell_box(page_w, c::base, {span(std::string(pad - 1, ' ') + sec.icon + " ", ink(acc, c::base, true)),
                                                  span(sec.title, ink(c::text, c::base, true)),
                                                  span("  " + fit(sec.about, std::max(4, page_w - text_width(sec.title) - 8)), ink(c::overlay1, c::base))}));
        head.push_back(blank(page_w, c::base));
        if (sec.key == "mouse") {  // how the wheel scrolls in this terminal, and a button to make it native
            const std::string term = v.term_name.empty() ? std::string("this terminal") : std::string(v.term_name);
            std::string state, how;
            std::uint32_t dot = c::yellow;
            switch (v.native_state) {
                case 3: state = "native scrollback, clicks work while scrolled"; dot = c::green; break;
                case 2: state = "asking " + term + "…"; dot = c::overlay1; break;
                case 1: state = "wheel lends the mouse for a moment"; how = " ✦ Set up native scrolling  s "; break;
                default: state = "the wheel is " + term + "'s own"; dot = c::green; break;
            }
            const Target st{Hit::native_setup, -1};
            std::vector<Element> k;
            k.push_back(span(std::string(pad - 1, ' ') + "● ", ink(dot, c::mantle, true)));
            k.push_back(span(term + "  ", ink(c::text, c::mantle, true)));
            k.push_back(span(fit(state, std::max(8, page_w - text_width(term) - text_width(how) - 6)), ink(c::subtext0, c::mantle)));
            k.push_back(spacer(c::mantle));
            if (!how.empty()) k.push_back(span(how, ink(hov(st) ? c::crust : acc, hov(st) ? acc : c::surface0, true), st));
            k.push_back(span(" ", ink(c::text, c::mantle)));
            head.push_back(cell_box(page_w, c::mantle, std::move(k)));
            head.push_back(blank(page_w, c::base));
        }
    }
    for (int i = 0; i < n; ++i) {
        const auto& r = rs[static_cast<std::size_t>(i)];
        if (r.sec != cur_sec) continue;
        const bool sel = i == selected;
        const Target row_t{Hit::setting, i};
        const bool h = hov(row_t);
        const std::uint32_t rb = sel ? c::surface0 : h ? c::mantle : c::base;
        const std::string bar = sel ? "▌" : " ";
        std::vector<Element> card;
        // its name, and -- changed -- a mark and the way back
        {
            std::vector<Element> k;
            k.push_back(span(bar, ink(acc, rb)));
            k.push_back(span(" " + r.label, ink(sel ? c::text : c::subtext1, rb, true)));
            if (r.picked != 0) k.push_back(span("  ●", ink(acc, rb, true)));
            k.push_back(spacer(rb));
            if (r.picked != 0 && !r.choices.empty()) {
                const Target rt{Hit::setting_reset, i};
                k.push_back(span(" ↺ " + fit(r.choices[0], 18) + " ", ink(hov(rt) ? c::crust : c::overlay1, hov(rt) ? acc : rb, hov(rt)), rt));
            }
            k.push_back(span(" ", ink(c::text, rb)));
            card.push_back(cell_box(page_w, rb, std::move(k), row_t));
        }
        // its choices
        {
            std::vector<Element> k;
            k.push_back(span(bar + "   ", ink(acc, rb)));
            if (!r.strip.empty()) {
                // a theme: ‹ its name › and its colours, ground first -- ←→ steps, ↵ the gallery
                const int nc = static_cast<int>(r.choices.size());
                const Target prev{Hit::setting_choice, i * kChoiceStride + (r.picked + nc - 1) % nc};
                const Target next{Hit::setting_choice, i * kChoiceStride + (r.picked + 1) % nc};
                const Target open{Hit::btn_theme, -1};
                k.push_back(span(" ‹ ", ink(hov(prev) ? c::crust : c::overlay1, hov(prev) ? acc : c::surface0, true), prev));
                k.push_back(span(" " + fit(r.choices[static_cast<std::size_t>(r.picked)], 22) + " ", ink(c::crust, acc, true), open));
                k.push_back(span(" › ", ink(hov(next) ? c::crust : c::overlay1, hov(next) ? acc : c::surface0, true), next));
                k.push_back(span("  ", ink(c::text, rb)));
                if (r.strip.size() >= 8) {
                    k.push_back(span(" Aa ", ink(r.strip[1], r.strip[0], true), open));
                    for (std::size_t s = 2; s < 8; ++s) k.push_back(span("●", ink(r.strip[s], r.strip[0]), open));
                    k.push_back(span(" ", ink(r.strip[1], r.strip[0]), open));
                }
                k.push_back(span("  " + std::to_string(r.picked + 1) + "/" + std::to_string(nc) + "  ", ink(c::overlay0, rb)));
                k.push_back(span(" ▤ all ", ink(hov(open) ? c::crust : acc, hov(open) ? acc : c::surface0, true), open));
            } else if (!r.swatches.empty()) {
                for (int ci = 0; ci < static_cast<int>(r.choices.size()); ++ci) {  // colours: a swatch each, ringed when chosen
                    const Target t{Hit::setting_choice, i * kChoiceStride + ci};
                    const bool on = ci == r.picked;
                    const std::uint32_t sw = r.swatches[static_cast<std::size_t>(ci)];
                    k.push_back(span(on ? "▐" : " ", ink(c::surface2, rb), t));
                    k.push_back(span("●", ink(sw, on ? c::surface2 : hov(t) ? c::surface1 : rb, true), t));
                    k.push_back(span(on ? "▌" : " ", ink(c::surface2, rb), t));
                }
                k.push_back(span("  " + r.choices[static_cast<std::size_t>(r.picked)], ink(c::subtext0, rb)));
            } else {
                for (int ci = 0; ci < static_cast<int>(r.choices.size()); ++ci) {
                    const Target t{Hit::setting_choice, i * kChoiceStride + ci};
                    const bool on = ci == r.picked, hc = hov(t);
                    k.push_back(span((on ? " ● " : " ○ ") + r.choices[static_cast<std::size_t>(ci)] + " ",
                                     ink(on ? c::crust : hc ? c::text : c::subtext0, on ? acc : hc ? c::surface1 : c::surface0, on), t));
                    k.push_back(span(" ", ink(c::text, rb)));
                }
            }
            k.push_back(spacer(rb));
            card.push_back(cell_box(page_w, rb, std::move(k), row_t));
        }
        // what it does: in full when it's the one you're on
        {
            const auto lines = wrap(r.help, inner - 4);
            const int show = sel ? std::min<int>(3, static_cast<int>(lines.size())) : 1;
            for (int l = 0; l < show && l < static_cast<int>(lines.size()); ++l) {
                std::string text = lines[static_cast<std::size_t>(l)];
                if (!sel && lines.size() > 1) text = fit(text + " …", inner - 4);
                if (sel && l == 2 && lines.size() > 3) text = fit(text + " …", inner - 4);
                card.push_back(cell_box(page_w, rb, {span(bar + "    ", ink(acc, rb)), span(text, ink(sel ? c::subtext0 : c::overlay0, rb).with_italic())}, row_t));
            }
        }
        card.push_back(blank(page_w, c::base));
        cards.push_back(std::move(card));
        card_of.push_back(i);
    }
    // what fits: from the first card, or later so the one you're on shows
    std::vector<Element> page = std::move(head);
    {
        const int room = body_h - static_cast<int>(page.size());
        std::size_t first = 0, sel_card = 0;
        for (std::size_t k = 0; k < card_of.size(); ++k)
            if (card_of[k] == selected) sel_card = k;
        const auto height = [&](std::size_t a, std::size_t b) {
            int hgt = 0;
            for (std::size_t k = a; k <= b && k < cards.size(); ++k) hgt += static_cast<int>(cards[k].size());
            return hgt;
        };
        while (first < sel_card && height(first, sel_card) > room) ++first;
        if (first > 0) page.push_back(cell_box(page_w, c::base, {span(std::string(pad + 2, ' ') + "▲ more", ink(c::overlay0, c::base))}));
        for (std::size_t k = first; k < cards.size(); ++k)
            for (auto& e : cards[k])
                if (static_cast<int>(page.size()) < body_h) page.push_back(std::move(e));
        while (static_cast<int>(page.size()) < body_h) page.push_back(blank(page_w, c::base));
    }
    Element page_col = vstack().width(m::Dimension::fixed(page_w)).bg(col(c::base))(std::move(page));

    // ── the file, last: where it is (or what's wrong with it), and a way into it
    Element file;
    {
        const Target ed{Hit::btn_edit_config, -1};
        const std::string btn = " ✎ Edit zero.vibe  e ";
        std::string path(v.settings_path);
        if (const char* home = std::getenv("HOME"); home && *home && path.starts_with(home)) path = "~" + path.substr(std::string_view(home).size());
        std::vector<Element> k;
        if (!v.settings_problem.empty())
            k.push_back(span(" ! " + fit(std::string(v.settings_problem), inner_w - text_width(btn) - 5), ink(c::peach, c::mantle, true)));
        else
            k.push_back(span(" ✓ " + fit(path + " · every change is saved there, and it's read the moment you save it", inner_w - text_width(btn) - 5),
                             ink(c::overlay1, c::mantle)));
        k.push_back(spacer(c::mantle));
        k.push_back(span(btn, ink(hov(ed) ? c::crust : c::text, hov(ed) ? acc : c::surface0, true), ed));
        k.push_back(span(" ", ink(c::text, c::mantle)));
        file = cell_box(inner_w, c::mantle, std::move(k));
    }

    if (side)
        return vstack().grow(1).bg(col(c::base))(
            hstack().bg(col(c::base))(std::move(nav), span(" ", ink(c::text, c::base)), std::move(page_col)), std::move(file));
    return vstack().grow(1).bg(col(c::base))(std::move(nav), std::move(page_col), std::move(file));
}

}  // namespace zero::ui::detail
