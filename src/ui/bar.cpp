// zero's tab bar: one row, inline under the prompt or along the bottom.

#include "view_common.hpp"

namespace zero::ui {
using namespace detail;

// ── the bar ───────────────────────────────────────────────────────────────
//
//  ⚡ zero   1 work •   2 api ·nvim   3 logs !   ＋              ⌃B  menu
//
Canvas bar(const BarView& v, int width) {
    acc = v.accent;
    acc2 = v.accent2;
    const auto hov = [&](Target t) { return v.hover == t; };
    if (v.confirm) {
        // a busy tab closed from the bar: the bar itself asks, and goes back
        // after (the panel keeps its own question for closes made there)
        const proto::TabInfo& t = *v.confirm;
        const Target yes{Hit::bar_close_yes, -1}, no{Hit::bar_close_no, -1}, keep{Hit::bar_close_keep, -1};
        const std::string doing = t.running && !t.command.empty() ? t.command : t.program;
        const bool frame = v.confirm_frame;
        const bool offer_keep = frame || v.confirm_keep;
        std::vector<Element> row;
        row.push_back(span(" ✕ ", ink(c::crust, c::red, true)));
        std::string name;
        if (frame) {
            row.push_back(span(" Close this frame", ink(c::red, c::mantle, true)));
        } else {
            row.push_back(span(" Close ", ink(c::red, c::mantle, true)));
            name = fit(t.label, std::max(8, width / 4));
            row.push_back(span(name, ink(c::text, c::mantle, true)));
        }
        row.push_back(span("?", ink(c::red, c::mantle, true)));
        const std::string a = frame ? " End it " : " Close ";
        const std::string b = " Keep running ";
        const std::string keys = offer_keep ? "  ↵ k esc " : "  ↵ esc ";
        const int tail = text_width(a) + 1 + (offer_keep ? text_width(b) + 1 : 0) + 8 + text_width(keys);
        const int room = width - 3 - (frame ? 17 : 7 + text_width(name)) - 1 - tail - 2;
        std::string why;
        if (!frame && t.panes > 1 && t.ends > 1) why = std::to_string(t.ends) + " shells end";
        else if (!doing.empty() && doing != t.label) why = fit(doing, std::max(4, room - 14)) + " is running";
        else why = "its shell is running";
        if (room > 12) row.push_back(span("  " + fit(why, room - 2), ink(c::subtext0, c::mantle)));
        row.push_back(spacer(c::mantle));
        row.push_back(span(a, ink(hov(yes) ? c::crust : c::red, hov(yes) ? c::red : c::surface0, true), yes));
        row.push_back(span(" ", ink(c::text, c::mantle)));
        if (offer_keep) {
            row.push_back(span(b, ink(hov(keep) ? c::crust : c::green, hov(keep) ? c::green : c::surface0, true), keep));
            row.push_back(span(" ", ink(c::text, c::mantle)));
        }
        row.push_back(span(" Cancel ", ink(hov(no) ? c::crust : c::text, hov(no) ? c::text : c::surface0, true), no));
        row.push_back(span(keys, ink(c::overlay0, c::mantle)));
        const Element root = hstack().width(m::Dimension::fixed(width)).height(m::Dimension::fixed(1)).bg(col(c::mantle))(std::move(row));
        return raster(root, width, 1, c::subtext0, c::mantle);
    }
    if (v.armed && v.picking > 0) {
        // ⌃B w: each frame shows a one-key label; the bar says what to press
        std::vector<Element> row;
        row.push_back(span(" " + prefix_label(v.prefix) + " w ", ink(c::crust, c::peach, true)));
        row.push_back(span("  go to frame  ", ink(c::text, c::mantle, true)));
        for (int k = 1; k <= std::min(v.picking, 9); ++k) {
            row.push_back(span(" " + std::to_string(k) + " ", ink(c::crust, acc, true)));
            row.push_back(span(" ", ink(c::text, c::mantle)));
        }
        if (v.picking > 9) {
            const int last = std::min(v.picking, 35);
            std::string letters(1, static_cast<char>(frame_key::label(10)));
            if (last > 10) letters += "–" + std::string(1, static_cast<char>(frame_key::label(static_cast<std::uint32_t>(last))));
            row.push_back(span(" " + letters + " ", ink(c::crust, acc, true)));
        }
        if (v.picking > 35) row.push_back(span(" arrows ", ink(c::overlay0, c::mantle)));
        row.push_back(spacer(c::mantle));
        row.push_back(span("esc ", ink(c::overlay0, c::mantle)));
        const Element root = hstack().width(m::Dimension::fixed(width)).height(m::Dimension::fixed(1)).bg(col(c::mantle))(std::move(row));
        return raster(root, width, 1, c::subtext0, c::mantle);
    }
    if (v.armed) {
        // ⌃B pressed: the bar becomes the keys, each a clickable chip
        std::vector<Element> row;
        row.push_back(span(" " + prefix_label(v.prefix) + " ", ink(c::crust, c::peach, true)));
        row.push_back(span(" ", ink(c::text, c::mantle)));
        int used = text_width(prefix_label(v.prefix)) + 3;
        int idx = 0;
        for (const auto& b : keys::bindings()) {
            const int action = idx++;  // its place in the enum, whether shown or not
            const char key = b.keys[0];
            std::string what{b.help};
            if (const auto cut = what.find(':'); cut != what.npos) what = what.substr(0, cut);
            if (const auto p = what.find(" ("); p != what.npos) what.resize(p);
            if (what.ends_with(" you were in")) what.resize(what.size() - 12);
            if (what.ends_with(" this tab")) what.resize(what.size() - 9);
            if (what.ends_with(" this frame")) what.resize(what.size() - 11);
            if (what.ends_with(" tab")) what.resize(what.size() - 4);
            if (what.ends_with(" the screen")) what.resize(what.size() - 11);
            if (what == "new") what = "new tab";
            if (what == "redraw" || what == "previous shell") continue;  // (rarely needed / ] has a twin: keep the strip short)
            if (v.split_only_hidden && (what == "zoom" || what == "go to frame")) continue;  // (only when split)
            while (!what.empty() && what.back() == ' ') what.pop_back();
            const Target t{Hit::action, action};
            const int w = 3 + text_width(what) + 3;
            if (used + w > width - 12) break;
            const bool h = hov(t);
            row.push_back(span(std::string(" ") + key + " ", ink(c::crust, h ? acc2 : acc, true), t));
            row.push_back(span(" " + what + " ", ink(h ? c::text : c::subtext0, h ? c::surface1 : c::surface0), t));
            row.push_back(span(" ", ink(c::text, c::mantle)));
            used += w;
        }
        row.push_back(spacer(c::mantle));
        row.push_back(span("esc ", ink(c::overlay0, c::mantle)));
        const Element root = hstack().width(m::Dimension::fixed(width)).height(m::Dimension::fixed(1)).bg(col(c::mantle))(std::move(row));
        return raster(root, width, 1, c::subtext0, c::mantle);
    }
    static const std::vector<proto::TabInfo> none;
    const auto& list = v.window ? v.window->tabs : none;
    const auto labels = tab_pill_labels(v.window, v.tab_pill);
    const int n = static_cast<int>(list.size());
    int cur = 0;
    for (int i = 0; i < n; ++i)
        if (list[static_cast<std::size_t>(i)].id == v.current_tab) cur = i;

    // ── right side, measured first: the tabs get what's left
    std::vector<Element> right;
    int rw = 0;
    const auto add_right = [&](std::string s, m::Style st, Target t = {}) {
        rw += text_width(s);
        right.push_back(span(std::move(s), st, t));
    };
    // Room is spent on the tabs first: secondary status, the clock and the
    // menu word give way before any visible tab loses its name.
    int natural = 0;  // the tabs as they'd like to be, + the window chip, ＋, the prefix chip
    for (std::size_t i = 0; i < labels.size(); ++i)
        natural += 4 + text_width(std::to_string(i + 1)) + std::min(text_width(labels[i]), 24) + 2;
    natural += (v.window ? std::min(text_width(v.window->name), 16) : 4) + 6 + 4 + 5;
    const int share_width = v.other_sized && !v.active
        ? text_width(" ↕ " + std::to_string(v.other_size.cols) + "×" + std::to_string(v.other_size.rows) + " · other terminal ")
        : v.others > 0 && !v.active
            ? text_width(v.others == 1 ? "◫ also open in another terminal " : "◫ also open in " + std::to_string(v.others) + " other terminals ")
            : 0;
    const int hidden_width = v.hidden > 0 && !v.active ? text_width(" ○ " + std::to_string(v.hidden) + " hidden ") : 0;
    const int clock_width = v.clock.empty() ? 0 : text_width("  " + std::string(v.clock) + " ");
    const int scrollback_width = v.lent && !v.active ? text_width(" ⇅ scrollback  ") : 0;
    const int nested_width = v.nested ? text_width(" inner · twice: this menu ") : 0;
    const bool tiny = width < 30;
    const bool tight = tiny || natural + share_width + hidden_width + clock_width + scrollback_width + nested_width +
                       (v.toast.empty() ? 0 : text_width(v.toast) + 4) + 6 > width;
    if (!v.toast.empty() && !tiny) {
        add_right("● ", ink(acc, c::mantle, true));
        const int toast_w = tight ? std::max(8, width / 3) : std::max(8, width / 2);
        add_right(fit(v.toast, toast_w) + "  ", ink(c::subtext1, c::mantle));
    }
    if (v.lent && !v.active && !tight) {
        add_right(" ⇅ scrollback ", ink(c::blue, c::mantle, true));
        add_right(" ", ink(c::text, c::mantle));
    }
    // Two terminals of different sizes on this window: the tab has the
    // other one's size (it's in use there). Say so; a click makes it this one's.
    if (v.other_sized && !v.active && !tiny) {
        const Target fit{Hit::fit, -1};
        const bool h = v.hover == fit;
        const std::string sz = std::to_string(v.other_size.cols) + "×" + std::to_string(v.other_size.rows);
        add_right(tight ? "↕" : h ? " ↕ fit here " : " ↕ " + sz + " · other terminal ", ink(h ? c::crust : c::peach, h ? c::peach : c::mantle, true), fit);
        add_right(" ", ink(c::text, c::mantle));
    } else if (v.others > 0 && !v.active && !tight) {
        add_right(v.others == 1 ? "◫ also open in another terminal " : "◫ also open in " + std::to_string(v.others) + " other terminals ", ink(c::overlay1, c::mantle));
    }
    const Target menu{Hit::logo, -1};
    if (v.hidden > 0 && !v.active && !tiny && !tight) {  // shells running hidden: a click shows the picker
        const Target pick{Hit::action, static_cast<int>(keys::Action::buffers)};
        const bool h = hov(pick);
        add_right(" ○ " + std::to_string(v.hidden) + " hidden ", ink(h ? c::crust : c::overlay1, h ? acc : c::mantle, h), pick);
        add_right(" ", ink(c::text, c::mantle));
    }
    if (v.active) {
        if (!tiny && !tight) {
            add_right("esc", ink(c::subtext1, c::mantle, true));
            add_right(" close ", ink(c::overlay1, c::mantle));
        }
    } else {
        const bool h = hov(menu);
        if (v.nested) {  // the prefix goes to the zero inside; twice is ours
            add_right(tiny ? prefix_label(v.prefix) : " " + prefix_label(v.prefix) + " ", ink(h ? c::crust : c::text, h ? acc : c::surface1, true), menu);
            if (!tight) add_right(" inner · twice: this menu ", ink(h ? c::text : c::overlay1, h ? c::surface0 : c::mantle, h), menu);
        } else {
            add_right(tiny ? prefix_label(v.prefix) : " " + prefix_label(v.prefix) + " ", ink(h ? c::crust : c::text, h ? acc : c::surface1, true), menu);
            // the word for newcomers: on arrival and under the pointer; else
            // the chip alone, and the bar stays quiet
            if ((v.menu_word || h) && !tight) add_right(" menu ", ink(h ? c::text : c::overlay1, h ? c::surface0 : c::mantle, h), menu);
            else add_right(" ", ink(c::text, c::mantle), menu);
        }
    }
    if (!v.clock.empty() && !tight) add_right("  " + std::string(v.clock) + " ", ink(c::overlay0, c::mantle));

    // ── left: the window (⚡ + its name), then its tabs, then ＋
    std::vector<Element> left;
    const Target logo{Hit::logo, -1};
    // tight: the window's name shrinks, then goes (a name of 1-2 letters is
    // noise). What the tabs leave counts: a phone's 44 columns hold "work".
    int tabs_need = 0;
    for (const auto& l : labels) tabs_need += 4 + std::min(text_width(l), 6);
    const int wcap = tight ? std::clamp(width - tabs_need - 12, std::min(width / 12, 10), 10) : 16;
    const std::string wname = !v.window ? std::string("zero")
                                : tight && wcap < 4 ? std::string{}
                                                    : fit(v.window->name, wcap);
    const std::string logo_s = tiny ? "⚡" : wname.empty() ? (v.active ? " ⚡ ✕ " : " ⚡ ")
                               : v.active   ? " ⚡ " + wname + " ✕ " : " ⚡ " + wname + " ▾ ";
    const int logo_w = text_width(logo_s);
    left.push_back(span(logo_s, ink(c::crust, acc, true), logo));
    left.push_back(span(" ", ink(c::text, c::mantle)));

    struct Tab {
        int i;
        std::string num, label, panes, extra;  // label: the full name; panes: " ⊞2"
        std::uint32_t extra_fg;
        int nw = 0;      // columns its name gets now (0: the number alone)
        std::string name;
        int w = 0;
    };
    std::vector<Tab> tabs;
    for (int i = 0; i < n; ++i) {
        const auto& s = list[static_cast<std::size_t>(i)];
        Tab t{i, std::to_string(i + 1), labels[static_cast<std::size_t>(i)],
              s.panes > 1 ? (s.zoomed ? " ▣ 1/" + std::to_string(s.panes) : " ⊞" + std::to_string(s.panes)) : "", "", c::overlay1, 0, {}, 0};
        const bool unseen = v.seen && i != cur &&
                            (!v.seen->contains(s.id) || v.seen->at(s.id) < s.active_ms);
        // output arriving right now in a tab you're not looking at: a spinner
        // that turns as the output does (it's drawn when output comes)
        const bool streaming = i != cur && v.heard && v.heard->contains(s.id) && v.now_ms - v.heard->at(s.id) < kLiveMs;
        static constexpr std::string_view spin[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
        if (s.bell && i != cur) t.extra = " !", t.extra_fg = c::red;
        else if (s.nested) t.extra = " ⇄", t.extra_fg = c::teal;
        else if (s.done == 2 && i != cur) t.extra = " ✗", t.extra_fg = c::red;
        else if (s.done == 1 && i != cur) t.extra = " ✓", t.extra_fg = c::green;
        else if (streaming) t.extra = " " + std::string(spin[(v.now_ms / 120) % 10]), t.extra_fg = c::teal;
        else if (s.running && i != cur) t.extra = " ◌", t.extra_fg = c::yellow;
        else if (unseen) t.extra = " •", t.extra_fg = c::peach;
        t.nw = std::min(text_width(t.label), 24);
        tabs.push_back(std::move(t));
    }
    // dragging: show the tab where it would land; hits are positions then
    const bool dragging = v.drag_from >= 0 && v.drag_from < n && v.drag_to >= 0 && v.drag_to < n;
    if (dragging && v.drag_from != v.drag_to) {
        Tab moved = tabs[static_cast<std::size_t>(v.drag_from)];
        tabs.erase(tabs.begin() + v.drag_from);
        tabs.insert(tabs.begin() + v.drag_to, std::move(moved));
    }
    int cpos = cur;  // where the current tab is now
    for (int k = 0; k < n; ++k)
        if (tabs[static_cast<std::size_t>(k)].i == cur) cpos = k;
    const int add_w = tiny ? text_width("＋") : 4;
    const int room = width - logo_w - 1 - add_w - rw - 1;
    // fit the tabs to the room:
    //   1. every name whole (up to 24 columns)
    //   2. names shorten evenly -- the longest loses a column, again and
    //      again -- to a readable floor (yours to 10, others to 5)
    //   3. if names still don't fit, tabs scroll out of sight around yours;
    //      a visible tab is never reduced to just its number
    //   4. use any spare room to grow the visible names again
    const auto width_of = [](const Tab& t) {
        // " 3 name • " -- or, the number alone, " 3• " / " 3 "
        const int ex = text_width(t.extra);
        return 1 + text_width(t.num) + (t.nw > 0 ? 1 + t.nw + text_width(t.panes) + ex : ex > 0 ? ex - 1 : 0) + 1;
    };
    // (a running total of the tabs' widths: each change adjusts it, so the
    // fitting below is linear in the tabs, never quadratic)
    int sum = 0;
    for (const auto& t : tabs) sum += width_of(t) + 1;
    const auto total = [&] { return sum; };
    const auto set_nw = [&](Tab& t, int nw) {
        sum -= width_of(t);
        t.nw = nw;
        sum += width_of(t);
    };
    const auto floor_of = [&](int j) {
        return std::min(j == cpos ? 10 : 5, text_width(tabs[static_cast<std::size_t>(j)].label));
    };
    if (n > 0) {
        // 2: the longest loses a column, again and again (ties: the first
        // one first) -- level by level, in index order, which is the same
        for (int top = 24; top > 0 && total() > room; --top)
            for (int j = 0; j < n && total() > room; ++j) {
                auto& t = tabs[static_cast<std::size_t>(j)];
                if (t.nw >= top && t.nw > floor_of(j)) set_nw(t, t.nw - 1);
            }
        auto& me = tabs[static_cast<std::size_t>(cpos)];
        // If the terminal is narrower than the current tab itself, shorten
        // only as much as physically required; normal overflow scrolls tabs.
        while (width_of(me) + 1 > room && me.nw > 0) set_nw(me, me.nw - 1);
        // If everything fits, give spare columns back to the names, current
        // first and then outward.
        if (total() <= room) {
            std::vector<int> order{cpos};
            for (int d = 1; d < n; ++d)
                for (const int j : {cpos + d, cpos - d})
                    if (j >= 0 && j < n) order.push_back(j);
            const auto want = [&](int j) { return std::min(text_width(tabs[static_cast<std::size_t>(j)].label), 24); };
            for (bool grew = true; grew;) {
                grew = false;
                for (const int j : order) {
                    if (total() >= room) break;  // (no column to spare: nothing can grow)
                    auto& t = tabs[static_cast<std::size_t>(j)];
                    const int was = t.nw;
                    const int to = t.nw == 0 ? std::min(3, want(j)) : t.nw + 1;
                    if (to == was || to > want(j)) continue;
                    set_nw(t, to);
                    if (total() > room) set_nw(t, was);
                    else grew = true;
                }
            }
        }
    }
    for (auto& t : tabs) {
        t.name = t.nw > 0 ? fit(t.label, t.nw) + t.panes : std::string{};
        t.w = width_of(t);
    }
    // "‹2 " and "3› ": their real widths, while tabs are hidden on that side
    const auto mark_w = [&](int f, int l) {
        return (f > 0 ? 2 + text_width(std::to_string(f)) : 0) + (l < n ? 2 + text_width(std::to_string(n - l)) : 0);
    };
    // the window of tabs shown: grow around the current one
    int first = 0, last = 0;  // [first, last)
    {
        int used = 0;
        first = last = std::clamp(cpos, 0, std::max(n - 1, 0));
        if (n > 0) {  // current tab is always kept in the visible window
            used = tabs[static_cast<std::size_t>(cpos)].w + 1;
            last = cpos + 1;
            for (bool grew = true; grew;) {
                grew = false;
                // (the markers: room for "‹N " and "N› " while anything is hidden)
                const auto marks = [&](int f, int l) { return mark_w(f, l); };
                if (last < n && used + tabs[static_cast<std::size_t>(last)].w + 1 + marks(first, last + 1) <= room) {
                    used += tabs[static_cast<std::size_t>(last++)].w + 1;
                    grew = true;
                }
                if (first > 0 && used + tabs[static_cast<std::size_t>(first - 1)].w + 1 + marks(first - 1, last) <= room) {
                    used += tabs[static_cast<std::size_t>(--first)].w + 1;
                    grew = true;
                }
            }
        }
    }
    if (n > 0 && (first > 0 || last < n)) {
        // scrolled: what's left of the room goes to the names on show, yours first
        int used = mark_w(first, last);
        for (int k = first; k < last; ++k) used += tabs[static_cast<std::size_t>(k)].w + 1;
        std::vector<int> order{cpos};
        for (int k = first; k < last; ++k)
            if (k != cpos) order.push_back(k);
        for (bool grew = true; grew;) {
            grew = false;
            for (const int j : order) {
                auto& t = tabs[static_cast<std::size_t>(j)];
                const int want = std::min(text_width(t.label), 24), was = t.nw, was_w = t.w;
                if (t.nw >= want) continue;
                t.nw = t.nw == 0 ? std::min(3, want) : t.nw + 1;
                t.w = width_of(t);
                if (used - was_w + t.w > room) t.nw = was, t.w = was_w;
                else used += t.w - was_w, grew = true;
            }
        }
        for (int k = first; k < last; ++k) {
            auto& t = tabs[static_cast<std::size_t>(k)];
            t.name = t.nw > 0 ? fit(t.label, t.nw) + t.panes : std::string{};
        }
    }
    // show scroll markers when they fit; on a very narrow bar, keep the current tab visible
    int shown_w = 0;
    for (int k = first; k < last; ++k) shown_w += tabs[static_cast<std::size_t>(k)].w + 1;
    const bool marks = shown_w + mark_w(first, last) <= room;
    if (!marks && n > 0 && cpos >= first && cpos < last) {  // no markers: their room goes to your name
        auto& me = tabs[static_cast<std::size_t>(cpos)];
        const int want = std::min(text_width(me.label), 24);
        while (me.nw < want) {
            const int was = me.nw, was_w = me.w;
            me.nw = me.nw == 0 ? std::min(3, want) : me.nw + 1;
            me.w = width_of(me);
            if (shown_w - was_w + me.w > room) { me.nw = was, me.w = was_w; break; }
            shown_w += me.w - was_w;
        }
        me.name = me.nw > 0 ? fit(me.label, me.nw) + me.panes : std::string{};
    }
    if (first > 0 && marks) left.push_back(span("‹" + std::to_string(first) + " ", ink(c::overlay0, c::mantle), Target{Hit::tab, first - 1}));
    for (int k = first; k < last; ++k) {
        const Tab& t = tabs[static_cast<std::size_t>(k)];
        const bool is_cur = t.i == cur;
        const bool held = dragging && t.i == v.drag_from;  // the one in your hand
        const Target tg{Hit::tab, dragging ? k : t.i}, close{Hit::tab_close, t.i};
        const bool h = !dragging && (hov(tg) || hov(close));
        const std::uint32_t bg = held ? acc : is_cur ? c::surface1 : h ? c::surface0 : c::mantle;
        std::vector<Element> kids;
        kids.push_back(span(" ", ink(c::text, bg)));
        if (h && !v.active) {
            // hovering offers ✕ in place of the number (same width: nothing moves)
            const bool hc = hov(close);
            kids.push_back(span(pad("✕", text_width(t.num)), ink(hc ? c::crust : c::red, hc ? c::red : bg, true), close));
        } else {
            kids.push_back(span(t.num, ink(held ? c::crust : is_cur ? acc : c::overlay0, bg, true)));
        }
        kids.push_back(span(" ", ink(c::text, bg)));  // (cell_box pads to t.w: no trailing space needed when it's the number alone)
        if (!t.name.empty()) kids.push_back(span(t.name, ink(held ? c::crust : is_cur ? c::text : h ? c::subtext1 : c::subtext0, bg, is_cur || held)));
        if (!t.extra.empty()) kids.push_back(span(t.name.empty() ? t.extra.substr(1) : t.extra, ink(t.extra_fg, bg, true)));
        if (!t.name.empty() || !t.extra.empty()) kids.push_back(span(" ", ink(c::text, bg)));
        left.push_back(cell_box(t.w, bg, std::move(kids), tg));
        left.push_back(span(" ", ink(c::text, c::mantle)));
    }
    if (last < n && marks) left.push_back(span(std::to_string(n - last) + "› ", ink(c::overlay0, c::mantle), Target{Hit::tab, last}));
    const Target add{Hit::add, -1};
    left.push_back(span(tiny ? "＋" : " ＋ ", ink(hov(add) ? c::crust : c::green, hov(add) ? c::green : c::mantle, true), add));

    std::vector<Element> row = std::move(left);
    row.push_back(spacer(c::mantle));
    for (auto& e : right) row.push_back(std::move(e));
    const Element root = hstack().width(m::Dimension::fixed(width)).height(m::Dimension::fixed(1)).bg(col(c::mantle))(std::move(row));
    Canvas cv = raster(root, width, 1, c::subtext0, c::mantle);
    // the logo pill: a mauve → pink sheen (brighter under the pointer)
    if (hov(logo) || v.active) cv.tint_bg(0, 0, logo_w, acc2, c::peach);
    else cv.tint_bg(0, 0, logo_w, acc, acc2);
    if (v.shine >= 0.f && logo_w > 1) {
        // a light crossing the chip (a window opened): a soft band, slanted
        // by nothing but its falloff, from left to right
        const float band = -4.f + v.shine * (static_cast<float>(logo_w) + 8.f);
        for (int x = 0; x < logo_w; ++x) {
            const float d = std::abs(static_cast<float>(x) - band);
            if (d >= 4.f) continue;
            const float k = 1.f - d / 4.f;
            const std::uint32_t base_bg = mix(hov(logo) || v.active ? acc2 : acc, hov(logo) || v.active ? c::peach : acc2,
                                              static_cast<float>(x) / static_cast<float>(logo_w - 1));
            cv.recolor(x, 0, c::crust, mix(base_bg, 0xffffff, 0.7f * k * k));
        }
    }
    return cv;
}

}  // namespace zero::ui
