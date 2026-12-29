// The client's pure logic: the prefix, the mouse live, selection, the history view.

#include "program_detail.hpp"

#include <filesystem>
#include <system_error>

namespace zero::client::detail {

// ── live: find the prefix, the bar clicks, forward the rest ───────────────

void run_action(Model& m, keys::Action a, Fx& fx) {
    using A = keys::Action;
    switch (a) {
        case A::switcher: open_panel(m, fx); break;
        case A::detach: fx.send(proto::Detach{}); break;
        case A::create: fx.send(new_tab(m)); break;
        case A::next: fx.send(proto::Cycle{1}); break;
        case A::previous: fx.send(proto::Cycle{-1}); break;
        case A::last: fx.send(proto::Cycle{0}); break;
        case A::rename: activate(m, {Hit::btn_rename, -1}, fx); break;
        case A::move_left:
        case A::move_right: {  // (the keys for dragging a tab)
            const auto* w = my_window(m);
            if (!w) break;
            const int n = static_cast<int>(w->tabs.size());
            int at = -1;
            for (int i = 0; i < n; ++i)
                if (w->tabs[static_cast<std::size_t>(i)].id == m.tab) at = i;
            const int to = at + (a == A::move_left ? -1 : 1);
            if (at < 0 || to < 0 || to >= n) break;
            fx.send(proto::MoveTab{m.tab, static_cast<std::uint32_t>(to)});
            fx.send(proto::List{});
            break;
        }
        case A::split_right:
        case A::split_down:
            close_panel(m, fx);
            fx.send(proto::Split{a == A::split_down, m.settings.shell_command()});  // (the shell you picked, as a new tab)
            break;
        case A::zoom_frame:
            if (m.split) fx.send(proto::ZoomFrame{});
            break;
        case A::pick_frame:
            if (!m.split) break;
            close_panel(m, fx);
            m.picking_frame = true;
            m.armed = true;  // (the next key is the frame's label)
            fx.send(proto::ShowNumbers{true});
            draw_bar(m, fx);
            break;
        case A::kill: {
            if (m.split) {  // split: just this frame
                const proto::TabInfo* tab = nullptr;
                if (const auto* w = my_window(m))
                    for (const auto& x : w->tabs)
                        if (x.id == m.tab) tab = &x;
                const auto policy = m.settings.confirm();
                const bool busy = tab && frame_busy(*tab, tab->focus_frame);  // (the focused frame's shell: the one that ends)
                if (tab && !m.open && (policy == "always" || (policy == "busy" && busy))) {
                    m.armed = false;
                    m.confirm_tab = tab->id;
                    m.confirm_frame = true;
                    m.bar_hover = {};
                    draw_bar(m, fx);
                    break;
                }
                fx.send(proto::CloseFrame{});
                break;
            }
            bool found = false;
            for (int i = 0; i < tab_count(m); ++i)
                if (tab_at(m, i)->id == m.tab) activate(m, {Hit::tab_close, i}, fx), found = true;
            if (!found && m.tab) fx.send(proto::Close{m.tab, {}});  // no listing yet: nothing to ask about
            break;
        }
        case A::redraw:
            fx.send(proto::Redraw{});
            draw_bar(m, fx);
            break;
        case A::help: open_panel(m, fx, PanelMode::keys); break;
        case A::history:
            close_panel(m, fx);
            begin_find(m, fx);
            break;
        case A::find: {
            const bool direct = !m.open;  // (⌃A /: esc takes you back where you were, not to the map)
            open_panel(m, fx);
            begin_search(m, fx);
            m.search_direct = direct;
            break;
        }
        case A::settings:
            open_panel(m, fx, PanelMode::settings);
            m.selected = 0;
            draw(m, fx);
            break;
    }
}

// ── the mouse, live ───────────────────────────────────────────────────────
//
// zero holds the mouse (any-motion, SGR) all the time, so the bar answers
// hover and clicks whatever runs inside. Everything else is routed:
//   - the program asked for the mouse: its events, re-encoded as it asked;
//   - it didn't: a left drag selects (word on double click, line on triple)
//     and copies with OSC 52, like the terminal would;
//   - the wheel over a program that doesn't want it lends the mouse back to
//     the terminal, so it scrolls the terminal's own scrollback; zero takes
//     it again on the next keystroke, a click back into the window, or a
//     third of a second after the wheel stops (see kLendFirst);
//   - on the alternate screen (less, man) the wheel becomes arrow keys, the
//     way terminals do it for programs that don't use the mouse.

// How long the terminal keeps the mouse after the wheel lends it. Zero can't
// see the wheel (or a click) meanwhile -- no terminal reports clicks without
// taking the wheel too (but passive tracking, 2029) -- so it can't see you
// stop: it takes the mouse back soon, and a tick right after means you were
// still scrolling: lent again at once, for longer. So the bar is zero's again
// a moment after the wheel stops (a third of a second; under one after a long
// scroll), and a long scroll loses at most one tick each time it's taken back.
// A press over the text while the terminal may be scrolled back: it gets the
// mouse for long enough to select there (a key, or focus, ends it sooner).

std::int64_t steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

/// Inline, the terminal's view may not be at the bottom (its own scrollback
/// was scrolled, and no key has brought it back since): where it reports the
/// pointer isn't where zero's rows are.
bool view_unsure(const Model& m) {
    return !m.view_bottom && !m.outer.fullscreen() && !m.outer.covered() && !m.history && !m.open && !m.split &&
           !m.outer.screen().on_alt_screen();
}

// ── what zero paints over the program's rows, and the pointer ───────────────────
//
// A selection (reversed cells) and the link under the pointer (underlined)
// are zero's paint over the program's rows. Both come off before program
// output reaches the terminal -- what scrolls into its own scrollback must
// be the program's text, never zero's highlight -- and go back on after,
// moved up by however many rows the output scrolled, as long as the text
// under them is still the same.

/// The pointer's shape (OSC 22: kitty, foot, Ghostty, WezTerm, xterm):
/// a hand over what clicks, an I-beam over text zero selects.
void set_pointer(Model& m, std::string_view shape, Fx& fx) {
    if (!m.outer.captured() || m.pointer == shape) return;
    m.pointer = shape;
    fx.out += "\x1b]22;" + m.pointer + "\x1b\\";
}
/// The terminal's own pointer again (before it gets the mouse back, or over
/// text a passive terminal selects itself): OSC 22 with no name, kitty's
/// reset -- "default" would pin the arrow over the terminal's text.
std::string reset_pointer(Model& m) {
    if (std::exchange(m.pointer, {}).empty()) return {};
    return "\x1b]22;\x1b\\";
}

bool sel_has_row(const Model& m, int r) { return m.selected_any && r >= m.sel.r0 && r <= m.sel.r1; }

/// Take the link underline off (its row as the program has it).
std::string unlink(Model& m) {
    if (!m.link) return {};
    const int r = m.link->span.r0;
    m.link.reset();
    if (m.open || m.history) return {};  // its row is covered (and comes back whole when uncovered)
    std::string out = m.outer.ui_begin() + m.outer.restore_rows(r, r);
    if (sel_has_row(m, r)) out += m.outer.paint_selection(m.sel);
    return out + m.outer.ui_end();
}

/// The link under the pointer is now `l` (or none): underline it.
void hover_link(Model& m, std::optional<Outer::Link> l, Fx& fx) {
    if (l == m.link) return;
    fx.out += unlink(m);
    m.link = std::move(l);
    if (!m.link) return;
    fx.out += m.outer.ui_begin() + m.outer.paint_link(m.link->span);
    if (sel_has_row(m, m.link->span.r0)) fx.out += m.outer.paint_selection(m.sel);
    fx.out += m.outer.ui_end();
}

/// Everything zero painted over the program's rows, off; the pointer back.
/// What leaving (detach, a restart, a lost server) puts on the terminal
/// before it's given back.
std::string goodbye(Model& m) {
    std::string out = unlink(m) + clear_selection(m) + reset_pointer(m);
    return out + m.outer.detach();
}

/// Output went by under a selection: follow it up the screen as the rows
/// scrolled, and paint it again. It stays while its rows are on the screen, even
/// as what is on them changes (a program that draws as it goes -- a spinner, a
/// streamed answer, a status line -- must not take away what you were selecting;
/// it was copied when you let go). It ends when its rows left the screen, or the
/// screen was cleared under it.
void keep_selection(Model& m, Fx& fx) {
    const std::uint64_t now = m.outer.pushed_rows();
    const int shift = static_cast<int>(std::min<std::uint64_t>(now - m.sel_pushed, 1u << 20));
    m.sel_pushed = now;
    for (Outer::Span* s : {&m.sel, &m.sel_anchor}) {
        s->r0 -= shift;
        s->r1 -= shift;
    }
    if (m.selecting && m.sel_anchor.r0 < 0) m.selecting = false;  // its anchor scrolled away mid-drag
    if (!m.selected_any) return;
    const auto blank = [](std::string_view t) { return t.find_first_not_of(" \t\r\n") == std::string_view::npos; };
    std::string text;
    if (m.sel.r0 >= 0 && m.sel.r1 <= sel_last_row(m)) text = m.outer.selection_text(m.sel);
    if (m.sel.r0 < 0 || m.sel.r1 > sel_last_row(m) || (blank(text) && !blank(m.sel_text))) {
        m.selected_any = m.selecting = false;  // (its rows were given back before the output)
        m.sel_text.clear();
        return;
    }
    m.sel_text = std::move(text);
    fx.out += m.outer.ui_begin() + m.outer.paint_selection(m.sel) + m.outer.ui_end();
}

void lend_mouse(Model& m, Fx& fx, int ms) {
    m.lent = true;
    fx.out += unlink(m) + reset_pointer(m);
    fx.out += m.outer.set_capture(false);
    fx.out += "\x1b[?1004h";  // focus reports: a click back into this window takes the mouse back (zero filters them)
    ++m.lend_gen;
    // Still scrolling? (a tick within moments of the timer taking it back)
    const bool still = m.lend_timed_out && m.lend_back_ms > 0 && steady_ms() - m.lend_back_ms < kStillScrolling;
    m.lend_ms = ms > 0 ? ms : still ? std::min(std::max(m.lend_ms, kLendFirst) * 2, kLendMax) : kLendFirst;
    m.lend_timed_out = false;
    m.lend_back_ms = 0;
    m.view_bottom = false;
    fx.cmds.push_back(Cmd::after("lend", std::chrono::milliseconds(m.lend_ms), Recapture{m.lend_gen}));
    m.bar_hover = {};
    draw_bar(m, fx);
}

void take_mouse(Model& m, Fx& fx) {
    if (!m.lent) return;
    m.lent = false;
    m.orphan_release = true;  // a release with no press: the click that straddled the hand-back
    m.orphan_until_ms = steady_ms() + 500;  // (later, it was a drag of the terminal's ending: not a click)
    if (m.outer.captured()) return;
    sync_mouse(m, fx);
    draw_bar(m, fx);
}

// ── who holds the mouse ──────────────────────────────────────────────────────────
//
// Mouse reporting is all or nothing in every terminal: whoever holds the
// mouse gets the wheel too. Inline, zero holds it (Mouse = auto): the bar
// answers a click or a hover at any time, a drag selects (and copies), a
// program that asked for the mouse gets it -- and the wheel is the
// terminal's own scrollback anyway: the first tick lends the mouse to the
// terminal, so its own scrollback scrolls natively -- on every terminal,
// nothing to set up; a key, a click back into the window (focus) or a pause
// in the scrolling takes it back.
// Shift+drag is always the terminal's own selection. Mouse = terminal: the
// terminal keeps it while zero is idle, zero takes it only while it's used.

/// zero holds the mouse even with nothing of its own on screen.
bool holds_mouse(const Model& m) {
    if (m.settings.mouse()) return true;  // Mouse = auto
    return m.outer.fullscreen() || m.split || m.settings.wheel_zero() || m.outer.program_wants_mouse();
}

/// Hold the mouse or let the terminal have it, as things are now.
void sync_mouse(Model& m, Fx& fx) {
    const bool ui = m.open || m.armed || m.history || m.selecting || m.program_drag || m.tab_drag >= 0;
    const bool want = ui || (holds_mouse(m) && !m.lent);
    // zero wants the wheel itself while its own views are up (the menu's list,
    // the history): no passive hold then. Nor while a tab is dragged:
    // the drag is zero's, and a passive terminal would select under it (one
    // that sees the hold change mid-press hands the gesture over)
    m.outer.set_need_wheel(m.open || m.history || m.settings.wheel_zero() || m.split || m.tab_drag >= 0);
    if (!want) {
        if (m.outer.captured()) fx.out += unlink(m) + reset_pointer(m);
        fx.out += m.outer.set_capture(false);
        return;
    }
    fx.out += m.outer.set_capture(true);  // (re-asks if the way to hold it changed: passive or not)
}

int sel_last_row(const Model& m) {
    return std::max(0, m.outer.bar_floating() ? m.outer.bar_row() - 1 : m.outer.program_size().rows - 1);
}

Outer::Span ordered(Outer::Span a, Outer::Span b) {
    // anchor a, head b: whichever comes first starts the selection
    const bool fwd = a.r0 < b.r0 || (a.r0 == b.r0 && a.c0 <= b.c1);
    return fwd ? Outer::Span{a.r0, a.c0, b.r1, b.c1} : Outer::Span{b.r0, b.c0, a.r1, a.c1};
}

void paint_sel(Model& m, Outer::Span next, Fx& fx) {
    fx.out += m.outer.ui_begin();
    if (m.selected_any) fx.out += m.outer.restore_rows(m.sel.r0, m.sel.r1);
    if (m.link && !sel_has_row(m, m.link->span.r0)) fx.out += m.outer.paint_link(m.link->span);  // (it was under the old one)
    m.sel = next;
    m.selected_any = true;
    m.sel_text = m.outer.selection_text(m.sel);
    m.sel_pushed = m.outer.pushed_rows();
    fx.out += m.outer.paint_selection(m.sel);
    fx.out += m.outer.ui_end();
}

/// What a press selects at (r, c): a cell, a word (double click), a line
/// (triple) -- the whole line, across the rows it wrapped onto.
Outer::Span unit_at(const Model& m, int r, int c) {
    if (m.clicks == 2) return m.outer.word_at(r, c);
    if (m.clicks >= 3) {
        int r0 = r, r1 = r;
        while (r0 > 0 && m.outer.wrapped(r0 - 1)) --r0;
        while (r1 < sel_last_row(m) && m.outer.wrapped(r1)) ++r1;
        return {r0, 0, r1, m.outer.full().cols - 1};
    }
    return {r, c, r, c};
}

void finish_selection(Model& m, Fx& fx) {
    m.selecting = false;
    if (!m.selected_any) return;
    const std::string text = m.outer.selection_text(m.sel);
    if (text.empty()) {
        fx.out += clear_selection(m);
        return;
    }
    if (!copy(m, text, fx)) return;  // (a middle click pastes it)
    const auto n = text.size();
    toast(m, "copied " + std::to_string(n) + (n == 1 ? " char" : " chars") + (m.sel.block ? " · block" : ""), fx);
}

/// Is `path` (paths::link_file: a name that isn't run) there, and no program?
static bool shown_not_run(const std::string& path) {
    namespace fs = std::filesystem;
    if (path.empty()) return false;
    std::error_code ec;
    const fs::file_status st = fs::status(fs::path(path), ec);
    if (ec || !(fs::is_directory(st) || fs::is_regular_file(st))) return false;
#if !MAYA_OS_WINDOWS
    if (fs::is_regular_file(st) && (st.permissions() & (fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec)) != fs::perms::none)
        return false;
#endif
    return true;
}

/// A link, opened: by the desktop here -- or, in a session over ssh where
/// there's no desktop to ask, copied for you to open.
void open_link(Model& m, const std::string& url, Fx& fx) {
    static constexpr std::string_view safe[] = {"http://", "https://", "file://", "mailto:", "ftp://"};
    if (std::ranges::none_of(safe, [&](std::string_view s) { return url.starts_with(s); })) {
        copy(m, url, fx);
        return toast(m, "copied the link (not opening " + url.substr(0, url.find(':')) + ": links)", fx);
    }
    // file://host/path names a file on `host`: the same path here is some
    // other file (a link printed over ssh, or by a file that says so)
    if (constexpr std::string_view f = "file://"; url.starts_with(f)) {
        const auto slash = url.find('/', f.size());
        if (!sys::is_this_host(std::string_view(url).substr(f.size(), slash == url.npos ? url.npos : slash - f.size()))) {
            copy(m, url, fx);
            return toast(m, "copied the link (that file is on another machine)", fx);
        }
        if (slash == url.npos || !shown_not_run(paths::link_file(std::string_view(url).substr(slash)))) {
            copy(m, url, fx);
            return toast(m, "copied the link (not a file to open: a program, or not there)", fx);
        }
    }
    if (std::getenv("SSH_CONNECTION") && !std::getenv("ZERO_OPENER")) {
        copy(m, url, fx);
        return toast(m, "copied the link (this machine has no browser here)", fx);
    }
    fx.cmds.emplace_back(OpenUrl{url});
    toast(m, "opening " + url, fx);
}

/// Paste `t`, as the terminal would.
void paste_text(const Model& m, std::string t, Fx& fx) {
    if (t.empty()) return;
    std::string out;
    for (std::size_t p; (p = t.find("\x1b[201~")) != std::string::npos;) t.erase(p, 6);  // (it can't end the paste early)
    if (m.outer.screen().bracketed_paste()) {
        out += "\x1b[200~" + t + "\x1b[201~";
    } else {
        std::ranges::replace(t, '\n', '\r');  // as a terminal pastes: Enter, not line feed
        out += t;
    }
    fx.send(proto::Input{std::move(out)});
}

// ── fullscreen scrolling ──────────────────────────────────────────────────
//
// On the alternate screen the terminal has no scrollback, which is why
// scrolling in tmux means a "copy mode". zero's server has every tab's
// history, so the wheel (or Shift+PgUp) just shows it: rows painted over
// the program's, a pill saying how far up you are, live output held back
// meanwhile. Wheel down to the bottom, esc, or simply typing: back to live.
// Shift+drag selects it, as the terminal always does.

/// Another terminal is in use, at its own size, and the tab is laid out for
/// that one: what you read here stays as it is, at your width -- until you
/// scroll, or the tab has this size again (Sizing).
bool reads_apart(const Model& m) {
    return m.history && m.hview && m.hist_cv.width() > 0 && !m.hist_unseen && !m.split && m.sizing.tab == m.tab && !m.sizing.here &&
           !m.settings.live_view();
}

/// The history view and all that is about it, gone (nothing painted: see end_scroll).
void forget_history(Model& m) {
    m.history = false;
    m.history_in_frame = false;
    m.history_x = m.history_y = m.history_w = m.history_h = 0;
    m.hview.reset();
    m.hist_cv = {};
    m.hselecting = m.hselected = false;
    m.hlink.reset();
    m.hkeys = false;
    m.hist_pushed = 0;
    m.hist_inflight = m.hist_stale = m.hist_moved = false;
    m.hist_unseen = m.hist_settle = m.hist_led = false;
    m.hist_of = 0;
    m.hist_others.clear();
    m.scroll_off = m.scroll_total = 0;
    m.find.clear();
    m.find_typing = false;
    m.find_at = -1;
}

/// Every place read in this tab, the one the view is on last (empty: none).
std::vector<Model::Reading> places(const Model& m) {
    if (!m.history || !m.outer.fullscreen()) return {};
    auto all = m.hist_others;
    if (m.scroll_off > 0 && m.hist_pushed > 0)
        all.push_back({m.hist_of, m.scroll_off, m.scroll_total, m.hist_pushed, m.find, m.find_at, m.outer.full(), m.hview});
    return all;
}

/// The view, on that place (nothing asked for or drawn yet).
void read_at(Model& m, Model::Reading r) {
    m.history = true;
    m.hist_of = r.of;
    m.scroll_off = r.off;
    m.scroll_total = r.total;
    m.hist_pushed = r.pushed;
    m.find = std::move(r.find);
    m.find_at = r.find_at;
}

/// Another tab is shown: the place in the one left is kept, and the one this
/// tab was left at comes back (under its screen, when that comes).
void switch_places(Model& m, std::uint32_t from) {
    auto left = m.history ? places(m) : std::move(m.hist_leaving);
    m.hist_leaving.clear();
    forget_history(m);
    if (m.settings.live_view()) left.clear();  // (the server knows where the tab is read, and says so: Follow)
    if (left.empty()) m.hist_left.erase(from);
    else m.hist_left[from] = std::move(left);
}

void return_to_place(Model& m, Fx& fx) {
    if (m.open || !m.outer.fullscreen()) return;
    auto at = m.hist_left.extract(m.tab);
    if (at.empty()) return;
    auto all = std::move(at.mapped());
    read_at(m, std::move(all.back()));
    all.pop_back();
    for (auto& o : all)
        if (o.screen != m.outer.full()) o.view.reset();
    m.hist_others = std::move(all);
    m.hist_unseen = m.hist_settle = true;
    m.hist_paced = false;
    refresh_history(m, fx, true);
}

/// The view goes to another frame, at its own place (nothing asked for yet);
/// the frame read until now stays where it is.
void read_frame(Model& m, std::uint32_t of) {
    auto all = places(m);
    const auto kept = std::ranges::find(all, of, &Model::Reading::of);
    Model::Reading next{.of = of};
    if (kept != all.end()) {
        next = std::move(*kept);
        all.erase(kept);
    }
    auto cv = std::move(m.hist_cv);
    forget_history(m);
    read_at(m, std::move(next));
    m.hist_others = std::move(all);
    m.hist_cv = std::move(cv);  // (still what's on screen)
    m.hist_settle = true;
}

/// The wheel over a frame: its own history moves, from its own place.
void wheel_frame(Model& m, std::uint32_t of, int delta, Fx& fx) {
    if (!m.history || !of || !m.hist_of || m.hist_of == of) {
        if (of) m.hist_of = of;
        return scroll_by(m, delta, fx);
    }
    if (delta < 0 && std::ranges::find(m.hist_others, of, &Model::Reading::of) == m.hist_others.end()) return;  // (it is at its bottom)
    read_frame(m, of);
    scroll_by(m, delta, fx);
}

/// The view is at its bottom: live again -- or, another frame still scrolled
/// back, on that one. `tell`: you took it there (Live view: the others go too).
void end_view(Model& m, Fx& fx, bool tell) {
    if (m.hist_others.empty()) return tell ? end_scroll(m, fx) : close_scroll(m, fx);
    if (tell && m.settings.live_view()) fx.send(proto::ScrollEnd{m.tab, m.hist_of});
    auto all = std::move(m.hist_others);
    auto cv = std::move(m.hist_cv);
    forget_history(m);
    read_at(m, std::move(all.back()));
    all.pop_back();
    m.hist_others = std::move(all);
    m.hist_cv = std::move(cv);
    m.hist_settle = true;
    m.hist_led = !tell;
    refresh_history(m, fx);
}

/// Places are counted against `pushed` from now on: the view, and what is
/// selected in it, keep the text they are on.
void count_from(Model& m, std::uint64_t pushed) {
    if (m.hist_pushed > 0 && pushed != m.hist_pushed) {
        const int shift = static_cast<int>(std::clamp<std::int64_t>(static_cast<std::int64_t>(pushed - m.hist_pushed), -(1 << 29), 1 << 29));
        m.scroll_off = std::max(0, m.scroll_off + shift);
        for (Outer::Span* s : {&m.hsel, &m.hanchor}) s->r0 -= shift, s->r1 -= shift;
        m.hkey_r -= shift;
        m.hlink.reset();
    }
    m.hist_pushed = pushed;
}

/// Live view: another terminal scrolled this tab, or took it back to live.
void follow_view(Model& m, const proto::Follow& f, Fx& fx) {
    if (f.tab != m.tab || !m.settings.live_view() || !m.outer.fullscreen()) return;
    m.hist_leaving.clear();
    if (m.open || m.find_typing) return;  // (busy here: the next turn of the wheel there)
    if (f.offset <= 0) {
        if (!m.history) return;
        if (!f.of) return close_scroll(m, fx);
        if (!m.hist_of || m.hist_of == f.of) return end_view(m, fx, false);
        if (std::erase_if(m.hist_others, [&](const auto& o) { return o.of == f.of; })) {
            m.hist_settle = true;  // (that frame is live again: what it wrote meanwhile shows)
            m.hist_paced = false;
            refresh_history(m, fx, true);
        }
        return;
    }
    if (m.history && m.hist_of && m.hist_of != f.of) read_frame(m, f.of);
    hide_pictures(m, fx);
    const bool opened = !std::exchange(m.history, true);
    m.hist_of = f.of;
    count_from(m, f.pushed);
    m.scroll_off = f.offset;
    m.find.clear();
    m.find_at = -1;
    m.hist_led = true;
    refresh_history(m, fx);
    if (opened) draw_bar(m, fx);
}

/// `leaving`: by ⌃A, the bar or the menu, which may go to another tab: the
/// place is kept until something is typed here.
void end_scroll(Model& m, Fx& fx, bool leaving) {
    if (!m.history) return;
    auto left = leaving ? places(m) : std::vector<Model::Reading>{};
    if (!leaving && m.settings.live_view()) fx.send(proto::ScrollEnd{m.tab});
    close_scroll(m, fx);
    m.hist_leaving = std::move(left);
}

/// ...without a word to the terminals that scroll along.
void close_scroll(Model& m, Fx& fx) {
    if (!m.history) return;
    m.hist_leaving.clear();
    forget_history(m);
    fx.out += m.outer.ui_begin() + m.outer.restore_rows(0, m.outer.program_size().rows - 1) + m.outer.ui_end();
    if (held_any(m) && !m.open) release_held(m, fx);
    show_pictures(m, fx);
    draw_bar(m, fx);
}

std::uint16_t view_rows(const Model& m) {
    if (m.split && m.history_in_frame && m.history_h > 0) return static_cast<std::uint16_t>(m.history_h);
    return static_cast<std::uint16_t>(m.outer.program_size().rows);
}

/// Ask for the view again (at the current place, with the search lit).
/// `again`: because output came, not because of anything done here. One at a
/// time: a trackpad's hundred turns are where they end, not a hundred views;
/// and for output, no more often than an eye can follow.
void refresh_history(Model& m, Fx& fx, bool again) {
    if (again && reads_apart(m)) {
        m.hist_stale = true;
        return;
    }
    if (m.hist_inflight || (again && m.hist_paced)) {
        (again ? m.hist_stale : m.hist_moved) = true;
        return;
    }
    if (again) {
        m.hist_paced = true;
        fx.cmds.push_back(Cmd::after("history-again", std::chrono::milliseconds(50), HistoryAgain{}));
    }
    m.hist_inflight = true;
    m.hist_asked_again = again;
    m.hist_stale = m.hist_moved = false;
    fx.send(proto::Scroll{m.scroll_off, view_rows(m), m.find, 0, m.find_at, m.hist_pushed, again || m.hist_led, m.tab, m.hist_of});
}

// ── the mouse over the history view ───────────────────────────────────────────────
//
// As over live output: drag selects (double click a word, triple a line,
// alt+drag a block, shift+click extends) and copies; a URL underlines under
// the pointer and ctrl+click opens it; middle click pastes. The selection is
// kept in rows counted from the live screen's top (view row - offset), so
// it stays on its text as the wheel moves the view.

/// Row y of the view, one string per column ("" for a wide glyph's right half).
std::vector<std::string> hv_cells(const Model& m, int y) {
    const int cols = m.outer.full().cols;
    std::vector<std::string> out(static_cast<std::size_t>(cols), " ");
    if (!m.hview || y < 0 || y >= static_cast<int>(m.hview->shot.rows.size())) return out;
    int col = 0;
    for (const auto& run : m.hview->shot.rows[static_cast<std::size_t>(y)])
        for (std::size_t i = 0; i < run.text.size() && col < cols;) {
            const glyph::Glyph cl = glyph::next(run.text, i);  // (a cluster is one cell to select, and one to copy)
            const std::string g = run.text.substr(i, cl.len);
            i += cl.len;
            const int w = cl.width;
            if (w == 0 && col > 0) {  // a combining mark: on the glyph before
                out[static_cast<std::size_t>(col - 1)] += g;
                continue;
            }
            out[static_cast<std::size_t>(col)] = g;
            if (w == 2 && col + 1 < cols) out[static_cast<std::size_t>(col + 1)] = "";
            col += std::max(w, 1);
        }
    return out;
}

/// View row y goes on (soft-wrapped) into the next.
bool hv_wrapped(const Model& m, int y) {
    return m.hview && y >= 0 && y < static_cast<int>(m.hview->shot.wrapped.size()) && m.hview->shot.wrapped[static_cast<std::size_t>(y)];
}

/// The selected text of the view (rows out of view are left out); a line
/// that wrapped comes out whole, as it was written.
std::string hv_text(const Model& m, Outer::Span s) {
    if (!m.hview) return {};
    const int off = m.hview->offset, cols = m.outer.full().cols;
    std::string out;
    bool joined = true;  // the next row goes straight on (first row, or after a soft wrap)
    for (int r = s.r0; r <= s.r1; ++r) {
        const int y = r + off;
        if (y < 0 || y >= static_cast<int>(m.hview->shot.rows.size())) continue;
        const auto cells = hv_cells(m, y);
        const int from = s.block ? std::min(s.c0, s.c1) : r == s.r0 ? s.c0 : 0;
        const int to = s.block ? std::max(s.c0, s.c1) : r == s.r1 ? s.c1 : cols - 1;
        std::string line;
        for (int c = std::max(from, 0); c <= std::min(to, cols - 1); ++c) line += cells[static_cast<std::size_t>(c)];
        const bool soft = !s.block && r < s.r1 && to >= cols - 1 && hv_wrapped(m, y);
        if (!soft)
            while (!line.empty() && line.back() == ' ') line.pop_back();
        if (!joined) out += '\n';
        out += line;
        joined = soft;
    }
    return out;
}

/// The word around column c of view row y (a run of the same kind of character).
Outer::Span hv_word(const Model& m, int y, int c) {
    const auto cells = hv_cells(m, y);
    const int n = static_cast<int>(cells.size()), r = y - m.hview->offset;
    if (c < 0 || c >= n) return {r, c, r, c};
    const auto cls = [&](int k) {
        const std::string& g = cells[static_cast<std::size_t>(k)];
        if (g.empty()) return -1;  // a wide glyph's other half: whatever it's next to
        if (g == " ") return 0;
        const unsigned char ch = static_cast<unsigned char>(g[0]);
        if (std::isalnum(ch) || ch >= 0x80 || std::string_view("_-./~:@%+=?&#").find(static_cast<char>(ch)) != std::string_view::npos) return 1;
        return 2 + ch;
    };
    const int k = cls(c) < 0 && c > 0 ? cls(c - 1) : cls(c);
    int a = c, b = c;
    while (a > 0 && (cls(a - 1) == k || cls(a - 1) < 0)) --a;
    while (b + 1 < n && (cls(b + 1) == k || cls(b + 1) < 0)) ++b;
    return {r, a, r, b};
}

/// A URL in the view's text under (y, c): http(s)://, file://, mailto:.
std::optional<Outer::Link> hv_link(const Model& m, int y, int c) {
    if (!m.hview) return std::nullopt;
    if (y >= 0 && y < static_cast<int>(m.hview->shot.rows.size())) {  // an OSC 8 hyperlink there: the run that carries it
        int col = 0;
        for (const auto& run : m.hview->shot.rows[static_cast<std::size_t>(y)]) {
            const int w = ui::text_width(run.text);
            if (!run.link.empty() && c >= col && c < col + w) {
                const int r = y - m.hview->offset;
                return Outer::Link{run.link, {r, col, r, col + w - 1}};
            }
            col += w;
        }
    }
    const auto cells = hv_cells(m, y);
    const int n = static_cast<int>(cells.size());
    if (c < 0 || c >= n) return std::nullopt;
    std::string line;
    std::vector<int> col_of;  // byte -> column
    for (int k = 0; k < n; ++k)
        for (char ch : cells[static_cast<std::size_t>(k)]) {
            line += ch;
            col_of.push_back(k);
        }
    static constexpr std::string_view schemes[] = {"https://", "http://", "file://", "mailto:"};
    for (std::size_t at = 0; at < line.size(); ++at) {
        const auto sc = std::ranges::find_if(schemes, [&](std::string_view s) { return std::string_view(line).substr(at).starts_with(s); });
        if (sc == std::end(schemes)) continue;
        std::size_t end = at + sc->size();
        while (end < line.size() && !std::isspace(static_cast<unsigned char>(line[end])) && std::string_view("\"'<>`").find(line[end]) == std::string_view::npos) ++end;
        while (end > at + sc->size() && std::string_view(".,;:!?)]}").find(line[end - 1]) != std::string_view::npos) --end;  // sentence punctuation
        if (end == at + sc->size()) continue;
        const int a = col_of[at], b = col_of[end - 1];
        if (c >= a && c <= b) {
            const int r = y - m.hview->offset;
            return Outer::Link{line.substr(at, end - at), {r, a, r, b}};
        }
        at = end - 1;
    }
    return std::nullopt;
}

bool hv_in(const Outer::Span& s, int r, int c) {
    if (r < s.r0 || r > s.r1) return false;
    if (s.block) return c >= std::min(s.c0, s.c1) && c <= std::max(s.c0, s.c1);
    return !(r == s.r0 && c < s.c0) && !(r == s.r1 && c > s.c1);
}

/// Draw the view: the server's rows, with zero's selection and link on top.
/// Whole (it just arrived) or only the rows that changed (the mouse moved).
void draw_history(Model& m, Fx& fx, bool whole) {
    if (!m.hview) return;
    const int off = m.hview->offset, W = m.outer.full().cols, H = m.outer.program_size().rows;
    const bool in_frame = m.split && m.history_in_frame && m.history_w > 0 && m.history_h > 0;
    const int view_w = in_frame ? m.history_w : W, view_h = in_frame ? m.history_h : H;
    const auto mark = [&](ui::Canvas& cv) {
        for (int y = 0; y < cv.height(); ++y)
            for (int x = 0; x < cv.width(); ++x) {
                if (m.hselected && hv_in(m.hsel, y - off, x)) cv.invert(x, y);
                if (m.hlink && hv_in(m.hlink->span, y - off, x)) cv.underline(x, y);
                if (m.hkeys && y - off == m.hkey_r && x == m.hkey_c) cv.recolor(x, y, ui::pal().crust, m.settings.accent());  // the moving end
            }
    };
    ui::Canvas cv;
    if (in_frame) {
        if (const toe::term::Model* base = m.outer.model()) {
            const proto::ScreenShot background = term::screen_shot(*base, H, W);
            cv = ui::history_frame(*m.hview, background, W, H, m.history_x, m.history_y, view_w, view_h,
                                   m.settings.accent(), m.find, m.find_typing, mark, held_any(m));
            for (const auto& o : m.hist_others)  // (the other frames scrolled back: as they were left)
                if (o.view && o.view->w > 0) cv.blit(ui::history(*o.view, o.view->w, o.view->h, m.settings.accent(), o.find), o.view->x, o.view->y);
        } else {
            cv = ui::history(*m.hview, W, H, m.settings.accent(), m.find, m.find_typing, mark, held_any(m));
        }
    } else {
        cv = ui::history(*m.hview, W, H, m.settings.accent(), m.find, m.find_typing, mark, held_any(m));
    }
    const std::int64_t at = m.hview->offset - static_cast<std::int64_t>(m.hview->pushed);
    const int top = in_frame ? m.history_y : 0;
    std::string shift;
    if (const std::int64_t by = at - m.hist_at; !whole && view_w == W && std::abs(by) < view_h && m.hist_cv.width() == cv.width() && m.hist_cv.height() == cv.height()) {
        shift = m.outer.shift_rows(top, view_h, static_cast<int>(by));  // (it scrolled: only what's new is sent)
        if (!shift.empty()) m.hist_cv.shift(top, view_h, static_cast<int>(by));
    }
    m.hist_at = at;
    if (const std::string drawn = whole ? cv.render(0) : cv.render_diff(m.hist_cv, 0); !shift.empty() || !drawn.empty())
        fx.out += m.outer.ui_begin() + shift + drawn + m.outer.ui_end() + "\x1b[?25l";
    m.hist_cv = std::move(cv);
}

void hist_mouse(Model& m, const Mouse& ev, Fx& fx) {
    constexpr int kLoneClick = 300;  // a second click sooner is a double click
    if (!m.hview) {  // (the view hasn't come yet)
        if (ev.wheel() && !ev.hwheel()) scroll_by(m, (ev.b & 1) ? -3 : 3, fx);
        return;
    }
    const bool in_frame = m.split && m.history_in_frame && m.history_w > 0 && m.history_h > 0;
    const int W = in_frame ? m.history_w : m.outer.full().cols;
    const int H = in_frame ? m.history_h : m.outer.program_size().rows;
    const int ox = in_frame ? m.history_x : 0, oy = in_frame ? m.history_y : 0;
    const int x = std::clamp(ev.x - 1 - ox, 0, W - 1), y = std::clamp(ev.y - 1 - oy, 0, H - 1);
    if (ev.press() || ev.wheel()) ++m.hclick_gen;  // (a lone click waiting to end it: it wasn't lone)
    const int off = m.hview->offset, r = y - off;
    const auto unit = [&](int row, int col) -> Outer::Span {  // row: stable
        if (m.clicks == 2) return hv_word(m, row + off, col);
        if (m.clicks >= 3) {  // the whole line, across the rows it wrapped onto
            int y0 = row + off, y1 = row + off;
            while (y0 > 0 && hv_wrapped(m, y0 - 1)) --y0;
            while (y1 + 1 < H && hv_wrapped(m, y1)) ++y1;
            return {y0 - off, 0, y1 - off, W - 1};
        }
        return {row, col, row, col};
    };
    const auto finish = [&] {
        m.hselecting = false;
        if (!m.hselected) return;
        const std::string text = hv_text(m, m.hsel);
        if (text.empty()) {
            m.hselected = false;
            return draw_history(m, fx, false);
        }
        if (copy(m, text, fx))
            toast(m, "copied " + std::to_string(text.size()) + (text.size() == 1 ? " char" : " chars") + (m.hsel.block ? " · block" : ""), fx);
    };

    if (ev.wheel()) {
        if (!ev.hwheel() && !ev.ctrl()) scroll_by(m, (ev.b & 1) ? -3 : 3, fx);  // (the selection rides along)
        return;
    }
    if (m.hselecting) {
        if (ev.motion() && !ev.buttons_up()) {
            const Outer::Span& a = m.hanchor;
            if (!m.hmoved && m.clicks == 1 && r == a.r0 && x == a.c0) return;  // a click until it leaves its cell
            m.hmoved = true;
            m.hsel = a.block ? Outer::Span{std::min(a.r0, r), a.c0, std::max(a.r0, r), x, true} : ordered(unit(a.r0, a.c0), unit(r, x));
            m.hselected = true;
            return draw_history(m, fx, false);
        }
        if (ev.extra()) return;
        // a click that stayed a click (no drag, no modifier): back to live, as
        // typing does -- once it's clear it isn't the first of a double click
        const bool lone = ev.release && !m.hmoved && m.clicks == 1 && !m.hanchor.block && !m.hselected;
        finish();
        if (lone) fx.cmds.push_back(Cmd::after("click-end", std::chrono::milliseconds(kLoneClick), ClickEnd{m.hclick_gen}));
        if (ev.release) return;  // (else its release was lost: this event goes on)
    }
    if (ev.extra()) return;
    if (ev.motion()) {  // a URL under the pointer lights up
        auto link = hv_link(m, y, x);
        set_pointer(m, link ? "pointer" : "text", fx);
        if (link != m.hlink) {
            m.hlink = std::move(link);
            draw_history(m, fx, false);
        }
        return;
    }
    if (ev.release) return;
    if (ev.button() == 2) return open_panel(m, fx);  // right click: the menu
    if (ev.button() == 1) {  // middle click: paste -- live again, as typing would be
        end_scroll(m, fx);
        return middle_paste(m, fx);
    }
    if (ev.button() != 0) return;
    if (ev.ctrl())
        if (const auto link = hv_link(m, y, x)) return open_link(m, link->url, fx);
    if (ev.shift() && m.hselected && !m.hsel.block) {  // shift+click: the selection reaches here
        m.hsel = ordered(unit(m.hanchor.r0, m.hanchor.c0), unit(r, x));
        draw_history(m, fx, false);
        m.hselecting = true;
        return finish();
    }
    const bool again = m.now_ms - m.last_click_ms < 400 && std::abs(x - m.last_click_x) <= 1 && y == m.last_click_y;
    m.clicks = again ? m.clicks % 3 + 1 : 1;
    m.last_click_ms = m.now_ms;
    m.last_click_x = x;
    m.last_click_y = y;
    m.hanchor = {r, x, r, x, ev.alt() && m.clicks == 1};
    m.hselecting = true;
    m.hmoved = false;
    m.hselected = m.clicks > 1;
    if (m.hselected) m.hsel = unit(r, x);
    draw_history(m, fx, false);
}

void scroll_by(Model& m, int delta, Fx& fx) {
    m.hist_led = false;
    const int want = std::clamp(m.scroll_off + std::clamp(delta, -(1 << 29), 1 << 29), 0, 1 << 29);  // ("g" again before the history said how long it is)
    if (!m.history) fx.out += m.outer.adopt();  // (zero's view takes every row: the terminal's go up, kept)
    if (m.history && m.scroll_total > 0 && want > m.scroll_total && m.scroll_off == m.scroll_total) return;
    if (want == 0 && m.find.empty() && !m.find_typing) return end_view(m, fx);  // the bottom: live again
    hide_pictures(m, fx);
    const bool opened = !std::exchange(m.history, true);
    if (opened) m.hist_leaving.clear();
    m.scroll_off = m.scroll_total > 0 ? std::min(want, m.scroll_total) : want;
    refresh_history(m, fx);
    if (opened) draw_bar(m, fx);  // (inline: it goes to the last row while the history covers the rest)
}

/// Jump to the next match: older (+1) or newer (-1) than the one we're on;
/// from the bottom when there isn't one yet (search as you type).
void find_next(Model& m, int dir, Fx& fx) {
    if (m.find.empty()) return;
    m.hist_inflight = true;
    m.hist_stale = false;
    m.hist_asked_again = false;
    m.hist_led = false;
    fx.send(proto::Scroll{m.scroll_off, view_rows(m), m.find, static_cast<std::int8_t>(dir), m.find_typing ? -1 : m.find_at, m.hist_pushed, false, m.tab, m.hist_of});
}

/// ⌃A h (or / while scrolled): search the tab's history.
void begin_find(Model& m, Fx& fx) {
    if (!m.history) fx.out += m.outer.adopt();
    hide_pictures(m, fx);
    m.history = true;
    m.hist_leaving.clear();
    m.find_typing = true;
    m.hist_led = false;
    m.find.clear();
    m.find_at = -1;
    refresh_history(m, fx);
    draw_bar(m, fx);
}

/// Input while the history is shown: ↑↓ PgUp PgDn g G and the wheel move;
/// / searches, n/N jump; esc / q go back; anything else goes back AND goes
/// to the program.

/// Selecting with the keyboard, as in an editor (letters still type and go
/// back to live): shift+arrows start a selection at the end of the text
/// shown (or at the end of the one the mouse made) and move its end,
/// shift+home/end go to the line's ends; ↵ or y copies; esc drops it.
/// Returns whether `r`'s first key was this; `i` moves past it.
bool keyboard_select(Model& m, std::string_view r, std::size_t& i, Fx& fx) {
    if (!m.hview) return false;
    struct Move {
        std::string_view seq;
        int dr, dc;
    };
    static constexpr Move moves[] = {{"\x1b[1;2A", -1, 0}, {"\x1b[1;2B", 1, 0},      {"\x1b[1;2D", 0, -1},
                                     {"\x1b[1;2C", 0, 1},  {"\x1b[1;2H", 0, -99999}, {"\x1b[1;2F", 0, 99999}};
    const bool in_frame = m.split && m.history_in_frame && m.history_w > 0;
    const int W = in_frame ? m.history_w : m.outer.full().cols, H = view_rows(m), off = m.hview->offset;
    if (m.hkeys) {
        if (r == "\x1b" || r.starts_with("\r") || r.starts_with("y")) {
            i += 1;
            if (r != "\x1b") {
                const std::string text = hv_text(m, m.hsel);
                if (!text.empty()) {
                    if (copy(m, text, fx)) toast(m, "copied " + std::to_string(text.size()) + (text.size() == 1 ? " char" : " chars"), fx);
                }
            }
            m.hkeys = m.hselected = false;
            draw_history(m, fx, false);
            return true;
        }
    }
    const auto mv = std::ranges::find_if(moves, [&](const Move& x) { return r.starts_with(x.seq); });
    if (mv == std::end(moves)) return false;
    i += mv->seq.size();
    if (!m.hkeys) {  // start: from the end of a selection, else after the last text shown
        m.hkeys = true;
        if (m.hselected) {
            m.hkey_r = m.hsel.r1;
            m.hkey_c = m.hsel.c1;
            m.hanchor = {m.hsel.r0, m.hsel.c0, m.hsel.r0, m.hsel.c0};
        } else {
            int y = H - 1;
            while (y > 0 && hv_text(m, {y - off, 0, y - off, W - 1}).empty()) --y;
            m.hkey_r = y - off;
            m.hkey_c = std::min(W - 1, ui::text_width(hv_text(m, {y - off, 0, y - off, W - 1})));
            m.hanchor = {m.hkey_r, m.hkey_c, m.hkey_r, m.hkey_c};
        }
        toast(m, "selecting · shift+arrows · ↵ copy · esc", fx);
    }
    m.hkey_r += mv->dr;
    m.hkey_c = std::clamp(m.hkey_c + mv->dc, 0, W - 1);
    // past the top or bottom of the view: the view follows (it stays scrolled back)
    const int y = m.hkey_r + off;
    if (y < 0) scroll_by(m, -y, fx);
    else if (y > H - 1) {
        if (m.scroll_off > 1) scroll_by(m, -std::min(y - (H - 1), m.scroll_off - 1), fx);
        else m.hkey_r = H - 1 - off;
    }
    m.hsel = ordered(m.hanchor, {m.hkey_r, m.hkey_c, m.hkey_r, m.hkey_c});
    m.hselected = true;
    draw_history(m, fx, false);
    return true;
}

void scroll_input(Model& m, std::string_view input, Fx& fx, std::string& rest) {
    const int page = std::max(1, view_rows(m) - 2);
    std::string buf = std::exchange(m.key_rest, {});
    buf.append(input);
    const std::string_view in = buf;
    std::size_t i = 0;
    while (i < in.size() && m.history) {
        const std::string_view r = in.substr(i);
        if (r.starts_with("\x1b[<")) {
            const std::size_t len = sgr_report_len(r);
            if (len == 0) {  // the rest of it is on its way
                m.key_rest.assign(r);
                return;
            }
            if (len == std::string_view::npos) {  // only looked like one
                i += 3;
                continue;
            }
            if (auto ev = parse_sgr_mouse(r.substr(0, len))) {
                if (ev->y - 1 == m.outer.bar_row() && ev->press()) {
                    end_scroll(m, fx, true);  // the bar: back to live, then it's a click like any other
                    rest.assign(r);
                    return;
                }
                if (m.split && ev->wheel() && !ev->hwheel() && !ev->ctrl())
                    fx.send(proto::FrameWheel{ev->x, ev->y, (ev->b & 1) ? -3 : 3});
                else
                    hist_mouse(m, *ev, fx);
            }
            i += len;
            continue;
        }
        if (m.find_typing) {  // the search field has the keys, one at a time
            std::string tail;
            if (keys::decode(r, tail, true).empty()) break;
            std::size_t len = r.size() - tail.size();  // just the first key's bytes
            for (std::size_t l = 1; l <= r.size(); ++l) {
                std::string t2;
                if (keys::decode(r.substr(0, l), t2, l == r.size()).size() == 1 && t2.empty()) {
                    len = l;
                    break;
                }
            }
            i += len;
            for (const Key& k : keys::decode(r.substr(0, len), tail, true)) {
                if (k.special == Special::escape) {
                    m.find_typing = false;
                    if (m.find.empty() && m.scroll_off == 0) return end_scroll(m, fx);
                    m.find.clear();
                    m.find_at = -1;
                    refresh_history(m, fx);
                } else if (k.special == Special::enter) {
                    m.find_typing = false;
                    refresh_history(m, fx);
                } else {
                    const std::string before = m.find;
                    edit_line(m.find, k);
                    if (m.find != before) {
                        m.find_at = -1;
                        if (m.find.empty()) refresh_history(m, fx);
                        else find_next(m, 1, fx);  // as you type: the newest match
                    }
                }
            }
            continue;
        }
        const auto key = [&](std::string_view seq, int delta) {
            if (!r.starts_with(seq)) return false;
            if (delta == 0) end_scroll(m, fx);
            else scroll_by(m, delta, fx);
            i += seq.size();
            return true;
        };
        if (r.starts_with("/")) {
            ++i;
            m.find_typing = true;
            m.find.clear();
            m.find_at = -1;
            refresh_history(m, fx);
            continue;
        }
        if (!m.find.empty() && (r.starts_with("n") || r.starts_with("N"))) {
            find_next(m, r[0] == 'n' ? 1 : -1, fx);
            ++i;
            continue;
        }
        if (keyboard_select(m, r, i, fx)) continue;
        if (key("\x1b[A", 1) || key("\x1bOA", 1) || key("k", 1) || key("\x1b[B", -1) || key("\x1bOB", -1) || key("j", -1) ||
            key("\x1b[5;2~", page) || key("\x1b[6;2~", -page) || key("\x1b[5~", page) || key("\x1b[6~", -page) ||
            key(" ", -page) || key("g", 1 << 30) || key("G", 0) || key("q", 0))
            continue;
        if (r == "\x1b") {  // the Esc key
            end_scroll(m, fx);
            return;
        }
        end_scroll(m, fx, true);  // typing: live again, and the key goes on (⌃A too, maybe to another tab)
        rest.assign(r);
        return;
    }
}

}  // namespace zero::client::detail
