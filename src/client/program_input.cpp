// The client's pure logic: live mouse and keys, terminal replies, attaching, program output.

#include "program_detail.hpp"

#include <maya/style/terminal_colors.hpp>  // the terminal's own colours: asked at attach, kept by maya

namespace zero::client::detail {

void live_mouse(Model& m, const Mouse& ev, std::string& out, Fx& fx) {
    // (a press, or any button held: whatever comes next isn't a click cut in two)
    struct Orphan {
        Model& m;
        const Mouse& ev;
        ~Orphan() {
            if (ev.press() || ev.release || (ev.motion() && !ev.buttons_up())) m.orphan_release = false;
        }
    } orphan{m, ev};
    const int x0 = ev.x - 1, y0 = ev.y - 1;
    const int cols = m.outer.full().cols, rows = m.outer.program_size().rows;
    const bool program = m.outer.program_wants_mouse() && !ev.shift();

    // A wheel anywhere in this terminal is activity here (the shared tab takes
    // its size) -- said first, before any gesture or region below returns:
    // below an inline bar, mid-selection. (Over the bar
    // it flips tabs instead, and Cycle counts as use itself.)
    if (ev.wheel() && y0 != m.outer.bar_row()) fx.send(proto::Use{});

    // ── gestures in progress. Each ends on its release -- or, when the release
    // never comes (let go outside the window; a terminal that drops one),
    // on the first motion with no button held, or the next press.

    // a press that went to the program keeps going there until released
    if (m.program_drag) {
        const int x = std::clamp(ev.x, 1, cols), y = std::clamp(ev.y, 1, rows);
        if (!ev.buttons_up()) {
            out += m.outer.mouse_for_program(ev.b, x, y, ev.release);
            if (ev.release) m.program_drag = false;
            return;
        }
        out += m.outer.mouse_for_program(m.press_b, x, y, true);  // its lost release, said now
        m.program_drag = false;
    }
    if (m.selecting) {
        if (ev.motion() && !ev.buttons_up()) {
            const Outer::Span& a = m.sel_anchor;
            const bool pane = a.right >= 0;  // inside one pane: its rows and columns
            const int r = pane ? std::clamp(y0, m.frame_top, m.frame_bottom) : std::clamp(y0, 0, sel_last_row(m));
            const int c = pane ? std::clamp(x0, a.left, a.right) : std::clamp(x0, 0, cols - 1);
            if (!m.sel_moved && m.clicks == 1 && r == a.r0 && c == a.c0) return;  // a click until it leaves its cell
            m.sel_moved = true;
            Outer::Span next = a.block ? Outer::Span{std::min(a.r0, r), a.c0, std::max(a.r0, r), c, true}
                                       : ordered(unit_at(m, a.r0, a.c0), unit_at(m, r, c));
            next.left = a.left;
            next.right = a.right;
            if (!m.selected_any || !(next == m.sel)) paint_sel(m, next, fx);
            return;
        }
        if (ev.wheel() || ev.extra()) return;
        finish_selection(m, fx);
        if (ev.release) return;  // (else: a lost release -- this event goes on)
    }
    // A tab pressed on the bar: drag it to reorder, or let go to pick it
    // (twice quickly: rename it). Like a browser's tabs.
    if (m.tab_drag >= 0 && (ev.buttons_up() || ev.press())) {  // its release was lost: never mind
        m.tab_drag = m.tab_drop = -1;
        m.tab_drag_active = false;
        m.tab_press_x = m.tab_press_y = -1;
        set_pointer(m, "default", fx);
        draw_bar(m, fx);
    }
    if (m.tab_drag >= 0) {
        const ui::Target t = y0 == m.outer.bar_row() ? m.bar_cv.hit(x0, 0) : ui::Target{};
        if (ev.motion()) {
            if (!m.tab_drag_active) {
                const int travel = std::abs(x0 - m.tab_press_x) + std::abs(y0 - m.tab_press_y);
                if (travel < 3) return;  // short pointer slips are still clicks
                m.tab_drag_active = true;
                set_pointer(m, "grabbing", fx);
                draw_bar(m, fx);
            }
            if (t.hit == Hit::tab && t.index != m.tab_drop) {
                m.tab_drop = t.index;
                draw_bar(m, fx);
            }
            return;
        }
        if (!ev.release) return;
        const int from = std::exchange(m.tab_drag, -1), to = std::exchange(m.tab_drop, -1);
        const bool dragged = std::exchange(m.tab_drag_active, false);
        m.tab_press_x = m.tab_press_y = -1;
        set_pointer(m, y0 == m.outer.bar_row() && t.hit != Hit::none ? "pointer" : "default", fx);
        if (y0 != m.outer.bar_row()) return draw_bar(m, fx);  // dropped off the bar: never mind
        if (dragged) {
            if (to >= 0 && to != from)
                if (const auto* tab = tab_at(m, from)) {
                    fx.send(proto::MoveTab{tab->id, static_cast<std::uint32_t>(to)});
                    fx.send(proto::List{});
                }
            return draw_bar(m, fx);  // a drag ending at its start doesn't also act as a click
        }
        const bool twice = m.now_ms - m.last_click_ms < 400 && m.last_click_y == -2 - from;
        m.last_click_ms = m.now_ms;
        m.last_click_y = -2 - from;  // (a tab, not a screen row)
        if (twice) {  // double click: rename it
            const int item = item_of_tab(m, from);
            if (item < 0) return draw_bar(m, fx);
            open_panel(m, fx);
            m.selected = item;
            return activate(m, {Hit::row_rename, item}, fx);
        }
        draw_bar(m, fx);
        return select_tab(m, from, fx);
    }

    if (y0 == m.outer.bar_row()) {
        const ui::Target t = m.bar_cv.hit(x0, 0);
        fx.out += unlink(m);
        if (ev.motion()) {
            set_pointer(m, t.hit == Hit::none ? "default" : "pointer", fx);
            if (!(t == m.bar_hover)) {
                m.bar_hover = t;
                draw_bar(m, fx);
            }
            return;
        }
        if (ev.wheel()) {  // over the bar: flip through tabs (up / left: back)
            if (tab_count(m) > 1) fx.send(proto::Cycle{static_cast<std::int8_t>((ev.b & 1) ? 1 : -1)});
            return;
        }
        if (ev.extra()) return;
        if (!ev.release && ev.button() == 1 && (t.hit == Hit::tab || t.hit == Hit::tab_close)) {
            fx.out += clear_selection(m);
            return activate(m, {Hit::tab_close, t.index}, fx);  // middle click: close it
        }
        if (ev.release || ev.button() != 0) {
            if (!ev.release && ev.button() == 2) open_panel(m, fx);  // right click: the menu
            // The mouse came back mid-click (the press went to the terminal
            // while it was lent, the release came to zero): it's the click
            // you meant -- on a button of the bar, do it.
            const bool orphan = m.orphan_release && steady_ms() < m.orphan_until_ms;
            if (ev.release && ev.button() == 0 && orphan && t.hit != Hit::none && t.hit != Hit::tab) {
                m.orphan_release = false;
                fx.out += clear_selection(m);
                return activate(m, t, fx);
            }
            if (ev.release && ev.button() == 0 && orphan && t.hit == Hit::tab && t.index >= 0 && t.index < tab_count(m)) {
                m.orphan_release = false;
                return select_tab(m, t.index, fx);
            }
            return;
        }
        fx.out += clear_selection(m);
        if (t.hit == Hit::tab && t.index >= 0 && t.index < tab_count(m)) {
            m.tab_drag = m.tab_drop = t.index;
            m.tab_drag_active = false;
            m.tab_press_x = x0;
            m.tab_press_y = y0;
            m.bar_hover = {};
            return draw_bar(m, fx);
        }
        activate(m, t, fx);
        return;
    }
    if (!(m.bar_hover == ui::Target{})) {
        m.bar_hover = {};
        draw_bar(m, fx);
    }
    if (m.confirm_tab && ev.press()) {  // a click away from the bar's question: keep the tab
        m.confirm_tab = 0;
        draw_bar(m, fx);
    }
    if (y0 >= rows) {  // below a floating bar: nothing there
        fx.out += unlink(m);
        return set_pointer(m, "default", fx);
    }
    if (m.split) {  // panes: the server knows which is where (focus, borders, each one's mouse)
        set_pointer(m, "default", fx);
        if (ev.press()) fx.out += clear_selection(m);
        // a left press may become a selection (the server answers FrameSelect): note where
        if (ev.press() && ev.button() == 0) {
            const bool again = m.now_ms - m.last_click_ms < 400 && std::abs(x0 - m.last_click_x) <= 1 && y0 == m.last_click_y;
            m.clicks = again ? m.clicks % 3 + 1 : 1;
            m.last_click_ms = m.now_ms;
            m.last_click_x = x0;
            m.last_click_y = y0;
            m.frame_down = true;
            m.frame_up = false;
            ++m.frame_seq;
            m.frame_px = m.frame_lx = x0;
            m.frame_py = m.frame_ly = y0;
            m.sel_anchor.block = ev.alt();
        } else if (ev.motion() && !ev.buttons_up()) {
            m.frame_lx = x0, m.frame_ly = y0;
        } else if (ev.release || ev.buttons_up()) {
            if (m.frame_down) m.frame_up = true;  // (the answer may still be on its way)
            m.frame_down = false;
        }
        fx.send(proto::FrameMouse{ev.b, ev.x, ev.y, ev.release, m.frame_seq});
        return;
    }

    if (ev.wheel()) {
        if (m.outer.grabbed_passive() && !program) return;  // (passive: the terminal scrolled already)
        if (program) {
            out += m.outer.mouse_for_program(ev.b, ev.x, ev.y, false);
        } else if (ev.hwheel() || ev.ctrl()) {
            // sideways, or ctrl (the terminal's zoom): nothing of zero's
        } else if (m.outer.screen().on_alt_screen()) {
            out += term::wheel_keys(*m.outer.model(), ev.b & 1);  // less, man: the wheel is arrows
        } else if (m.outer.fullscreen() || m.settings.wheel_zero()) {
            fx.out += unlink(m);
            scroll_by(m, (ev.b & 1) ? -3 : 3, fx);  // the tab's own history, shown by zero (clicks keep working)
        } else {
            // Down, with the terminal's view at the bottom already: there's
            // nothing to scroll -- handing the mouse over would only cost the
            // next click. (A second one quickly: the view wasn't, after all.)
            if ((ev.b & 1) && m.view_bottom) {
                const std::int64_t now = steady_ms();
                const bool again = m.bottom_down_ms > 0 && now - m.bottom_down_ms < 500;
                m.bottom_down_ms = now;
                if (!again) return;
            }
            m.bottom_down_ms = 0;
            lend_mouse(m, fx);  // the terminal's own scrollback takes it from here
        }
        return;
    }
    if (program) {
        fx.out += unlink(m);
        set_pointer(m, "default", fx);
        const std::string bytes = m.outer.mouse_for_program(ev.b, ev.x, ev.y, ev.release);
        out += bytes;
        if (ev.press() && !bytes.empty()) {
            m.program_drag = true;
            m.press_b = ev.b;
        }
        if (ev.press()) fx.out += clear_selection(m);
        return;
    }
    if (ev.extra()) return;  // back / forward: nothing here
    // Passive hold: hover, selection, links and the clipboard over the text
    // are the terminal's own (it reports them with "handled"); zero answers
    // its bar, its menu and programs' clicks only.
    if (m.outer.grabbed_passive()) {
        if (ev.motion()) fx.out += reset_pointer(m);  // off the bar: the terminal's own pointer (its I-beam, its links)
        if (ev.press() && ev.button() == 2 && !ev.handled) open_panel(m, fx);  // right click: the menu
        return;
    }
    // The wheel scrolled the terminal's own scrollback, and nothing since
    // has brought its view back down (a key does, on every terminal): it may
    // still show older lines, and it reports the pointer on what IT shows --
    // no terminal says how far it's scrolled. zero's rows aren't those, so
    // it neither underlines nor selects: a press hands the mouse straight to
    // the terminal, whose own selection lands on the line you see.
    if (view_unsure(m)) {
        if (ev.motion()) {
            hover_link(m, std::nullopt, fx);
            fx.out += reset_pointer(m);
            return;
        }
        if (ev.press() && ev.button() == 0) {
            lend_mouse(m, fx, kLendSelect);
            toast(m, "after scrolling, your terminal selects: drag again · a key gives zero the mouse back", fx);
            return;
        }
    }
    if (ev.motion()) {  // the pointer over text: a link under it lights up
        auto link = m.outer.link_at(y0, x0);
        set_pointer(m, link ? "pointer" : "text", fx);
        return hover_link(m, std::move(link), fx);
    }
    if (ev.release) return;
    if (ev.button() == 2) return open_panel(m, fx);  // right click: the menu
    if (ev.button() == 1) return middle_paste(m, fx);
    if (ev.button() != 0) return;

    // left press over a program that doesn't use the mouse
    const int r = std::clamp(y0, 0, sel_last_row(m)), c = std::clamp(x0, 0, cols - 1);
    if (ev.ctrl())  // ctrl+click: open the link there
        if (const auto link = m.outer.link_at(y0, x0)) return open_link(m, link->url, fx);
    if (ev.shift() && m.selected_any && !m.sel.block) {  // shift+click: the selection reaches here
        m.sel_pushed = m.outer.pushed_rows();
        paint_sel(m, ordered(unit_at(m, m.sel_anchor.r0, m.sel_anchor.c0), unit_at(m, r, c)), fx);
        return finish_selection(m, fx);
    }
    // select: drag for text, double click a word, triple a line, alt+drag a block
    const bool again = m.now_ms - m.last_click_ms < 400 && std::abs(x0 - m.last_click_x) <= 1 && y0 == m.last_click_y;
    m.clicks = again ? m.clicks % 3 + 1 : 1;
    m.last_click_ms = m.now_ms;
    m.last_click_x = x0;
    m.last_click_y = y0;
    fx.out += clear_selection(m);
    m.sel_anchor = {r, c, r, c, ev.alt() && m.clicks == 1};
    m.sel_pushed = m.outer.pushed_rows();
    m.selecting = true;
    m.sel_moved = false;
    if (m.clicks > 1) paint_sel(m, unit_at(m, r, c), fx);
}

void live_input(Model& m, std::string_view input, Fx& fx) {
    std::string buf = std::exchange(m.key_rest, {});
    buf.append(input);
    const std::string_view in = buf;
    std::string out;
    std::size_t i = 0;
    const auto keystroke = [&] {
        // typing: the terminal brings its view to the bottom (as nearly all do)
        m.view_bottom = true;
        // typing: the mouse comes back to zero, a selection goes away
        take_mouse(m, fx);
        fx.out += clear_selection(m);
    };
    while (i < in.size()) {
        // A paste is text for the program: never the answer to the bar's
        // question (a pasted "y" would close the tab), never the key after
        // the prefix (a pasted "x" would ask to). Both are let go, and it
        // goes on as pasted.
        if ((m.confirm_tab || m.armed) && !m.in_paste && in.substr(i).starts_with("\x1b[200~")) {
            m.confirm_tab = 0;
            m.armed = false;
            if (std::exchange(m.picking_frame, false)) fx.send(proto::ShowNumbers{false});
            draw_bar(m, fx);
        }
        // the bar asks to close a tab: y / ↵ close it, n / esc keep it, any
        // other key keeps it and goes on as typed (mouse reports go on: the
        // bar's buttons answer too)
        if (m.confirm_tab && !m.in_paste && !in.substr(i).starts_with("\x1b[<") && !in.substr(i).starts_with("\x1b[M")) {
            std::string rest;
            const auto ks = keys::decode(in.substr(i), rest, false);
            if (ks.empty()) {
                if (rest.size() < in.size() - i) {  // only a key release went by
                    i = in.size() - rest.size();
                    continue;
                }
                if (!rest.empty() && rest.size() < 32) m.key_rest.assign(rest);  // the key is still arriving
                break;
            }
            const Key k = ks.front();
            const bool yes = (k.cp == U'y' || k.cp == U'Y' || k.special == Special::enter) && !k.ctrl && !k.alt;
            const bool no = k.special == Special::escape || ((k.cp == U'n' || k.cp == U'N') && !k.ctrl && !k.alt);
            if (yes || no) {
                std::size_t used = in.size() - i - rest.size();
                for (std::size_t len = 1; len <= in.size() - i; ++len) {
                    std::string r2;
                    if (keys::decode(in.substr(i, len), r2, false).size() == 1 && r2.empty()) {
                        used = len;
                        break;
                    }
                }
                i += used;
                keystroke();
                activate(m, {yes ? Hit::bar_close_yes : Hit::bar_close_no, -1}, fx);
                continue;
            }
            m.confirm_tab = 0;  // something else: never mind, and it goes on as typed
            draw_bar(m, fx);
            continue;
        }
        if (m.armed) {
            std::string rest;
            const auto ks = keys::decode(in.substr(i), rest, false);
            if (ks.empty()) {
                if (rest.size() < in.size() - i) {  // only a key release went by
                    i = in.size() - rest.size();
                    continue;
                }
                if (!rest.empty() && rest.size() < 32) m.key_rest.assign(rest);  // the key is still arriving
                break;
            }
            m.armed = false;
            const Key k = ks.front();
            std::size_t used = in.size() - i - rest.size();
            for (std::size_t len = 1; len <= in.size() - i; ++len) {
                std::string r2;
                if (keys::decode(in.substr(i, len), r2, false).size() == 1 && r2.empty()) {  // (false: a lone ESC is the start of a sequence here)
                    used = len;
                    break;
                }
            }
            i += used;
            keystroke();
            if (k.ctrl && k.cp == static_cast<char32_t>(m.prefix)) {
                out += keys::prefix_bytes(m.prefix);
                draw_bar(m, fx);
                continue;
            }
            if (m.picking_frame) {  // ⌃A w, then: press the frame's label; anything else (esc too): never mind
                m.picking_frame = false;
                fx.send(proto::ShowNumbers{false});
                const auto position = (!k.ctrl && !k.alt && k.special == Special::none) ? frame_key::position(k.cp) : 0;
                if (position > 0) fx.send(proto::FocusFrame{0, static_cast<std::uint8_t>(position)});
                draw_bar(m, fx);
                continue;
            }
            if (k.special == Special::escape) {
                draw_bar(m, fx);
                continue;
            }
            if (!out.empty()) fx.send(proto::Input{std::exchange(out, {})});
            if (m.split && (k.special == Special::left || k.special == Special::right || k.special == Special::up ||
                            k.special == Special::down)) {
                const std::int8_t dir = k.special == Special::left ? 0 : k.special == Special::right ? 1 : k.special == Special::up ? 2 : 3;
                if (k.shift) {  // ⌃A Shift+arrow: move the border; more Shift+arrows keep going
                    fx.send(proto::ResizeFrame{dir});
                    m.resize_until = m.now_ms + 800;
                } else {        // ⌃A arrow: the next pane that way
                    fx.send(proto::FocusFrame{dir});
                }
                draw_bar(m, fx);
                continue;
            }
            if (k.cp >= U'1' && k.cp <= U'9' && !k.ctrl) {
                select_tab(m, static_cast<int>(k.cp - U'1'), fx);
            } else if (auto a = keys::lookup(k.cp)) {
                run_action(m, *a, fx);
            } else {
                open_panel(m, fx);  // an unknown key: show what there is
            }
            if (m.open) return panel_input(m, in.substr(i), fx);
            if (m.history) {  // ⌃A h: what follows is the search
                std::string tail;
                scroll_input(m, in.substr(i), fx, tail);
                if (!tail.empty()) live_input(m, tail, fx);
                return;
            }
            continue;
        }
        const std::string_view rest = in.substr(i);
        // a prefix held for a zero inside: anything but a second prefix sends it on first
        if (m.nested_held && !keys::match_prefix(rest, m.prefix)) {
            // (an unfinished ESC sequence may yet be the prefix: the code
            // below holds it until the rest arrives, and comes back here)
            const bool unfinished = rest[0] == '\x1b' && rest.size() < 32 &&
                                    rest.find_first_of("ABCDHFPQRSZu~", 2) == std::string_view::npos && rest.find('m') == std::string_view::npos;
            if (!unfinished) out += *std::exchange(m.nested_held, std::nullopt);
        }
        // Terminal reports that aren't typing: the attach-time cursor reply
        // arriving late (ESC [ row ; col R), and the tail of a mouse report
        // whose start was dropped (digits;digits;digits M) -- neither may
        // reach the program as keys.
        if (!m.in_paste) {
            if (rest.starts_with("\x1bP>|")) {  // the attach-time XTVERSION answer, late: not keys
                const auto e = rest.find("\x1b\\");
                if (e == std::string_view::npos && rest.size() < 256) {
                    m.key_rest.assign(rest);
                    break;
                }
                if (e != std::string_view::npos) {
                    i += e + 2;
                    continue;
                }
            }
            const auto report = [&](std::size_t from, std::string_view finals) -> std::size_t {
                std::size_t j = from;
                int fields = 0;
                while (j < rest.size()) {
                    std::size_t k = j;
                    while (k < rest.size() && rest[k] >= '0' && rest[k] <= '9') ++k;
                    if (k == j) return 0;
                    ++fields;
                    j = k;
                    if (j < rest.size() && rest[j] == ';') {
                        ++j;
                        continue;
                    }
                    break;
                }
                return j < rest.size() && finals.find(rest[j]) != finals.npos ? j + 1 + (fields << 16) : 0;
            };
            if (m.now_ms < m.late_cpr_until && rest.starts_with("\x1b[")) {
                if (const std::size_t r = report(2, "R"); r && (r >> 16) == 2) {
                    i += r & 0xffff;
                    if (m.late_cpr_more > 0) --m.late_cpr_more;  // (the cluster probe asked twice)
                    else m.late_cpr_until = 0;
                    continue;
                }
            }
            if (m.now_ms < m.mouse_tail_until && rest[0] >= '0' && rest[0] <= '9') {
                if (const std::size_t r = report(0, "Mm"); r && static_cast<int>(r >> 16) == m.mouse_tail_fields) {
                    i += r & 0xffff;
                    m.mouse_tail_until = 0;
                    continue;
                }
            }
        }
        // A read can end in the middle of an escape sequence (⌃A from kitty
        // or neovim is ESC [ 98 ; 5 u, the end of a paste is ESC [ 201 ~).
        // Hold the start back until the rest arrives -- forwarded now, the
        // prefix would reach the program, or a paste would never end. A lone
        // ESC (the Esc key) goes on after 25 ms (EscTimeout).
        if (rest[0] == '\x1b' && rest.size() < 32) {
            bool open = rest.size() == 1 || (rest.size() == 2 && (rest[1] == '[' || rest[1] == 'O'));
            if (!open && rest[1] == '[') {
                open = true;
                for (std::size_t j = 2; j < rest.size() && open; ++j)
                    if (rest[j] >= 0x40 && rest[j] <= 0x7e) open = false;
            }
            if (open) {
                m.key_rest.assign(rest);
                break;
            }
        }
        if (rest.starts_with("\x1b[200~")) m.in_paste = true;
        if (rest.starts_with("\x1b[201~")) m.in_paste = false;
        // Fullscreen: Shift+PgUp scrolls the tab's history (the terminal
        // can't: zero is on its alternate screen).
        if (m.outer.fullscreen() && !m.outer.screen().on_alt_screen() && rest.starts_with("\x1b[5;2~")) {
            if (!out.empty()) fx.send(proto::Input{std::exchange(out, {})});
            i += 6;
            scroll_by(m, std::max(1, m.outer.program_size().rows - 2), fx);
            if (m.history) {
                std::string tail;
                scroll_input(m, in.substr(i), fx, tail);
                if (!tail.empty()) live_input(m, tail, fx);
                return;
            }
            continue;
        }
        // Just resized a pane: Shift+arrows keep resizing for a moment.
        if (m.split && m.now_ms < m.resize_until && rest.size() >= 6 && rest.starts_with("\x1b[1;2") &&
            std::string_view("DCAB").find(rest[5]) != std::string_view::npos) {
            if (!out.empty()) fx.send(proto::Input{std::exchange(out, {})});
            const char f = rest[5];
            fx.send(proto::ResizeFrame{static_cast<std::int8_t>(f == 'D' ? 0 : f == 'C' ? 1 : f == 'A' ? 2 : 3)});
            m.resize_until = m.now_ms + 800;
            i += 6;
            continue;
        }
        // A selection on screen (made with the mouse): shift+arrows move its end,
        // shift+home/end along the line, ↵ copies -- as in an editor. With no
        // selection those keys are the program's, untouched.
        if (!m.in_paste && m.selected_any && !m.selecting && !m.sel.block && m.sel.right < 0) {
            struct Move {
                std::string_view seq;
                int dr, dc;
            };
            static constexpr Move moves[] = {{"\x1b[1;2A", -1, 0}, {"\x1b[1;2B", 1, 0},       {"\x1b[1;2D", 0, -1},
                                             {"\x1b[1;2C", 0, 1},  {"\x1b[1;2H", 0, -99999}, {"\x1b[1;2F", 0, 99999}};
            if (const auto mv = std::ranges::find_if(moves, [&](const Move& x) { return rest.starts_with(x.seq); }); mv != std::end(moves)) {
                // forward keys move the end, backward ones the start (the selection's own direction isn't known after a click)
                const bool head_last = mv->dr > 0 || mv->dc > 0;
                int r = head_last ? m.sel.r1 : m.sel.r0, c = head_last ? m.sel.c1 : m.sel.c0;
                r = std::clamp(r + mv->dr, 0, sel_last_row(m));
                c = std::clamp(c + mv->dc, 0, m.outer.full().cols - 1);
                const Outer::Span a = head_last ? Outer::Span{m.sel.r0, m.sel.c0, m.sel.r0, m.sel.c0} : Outer::Span{m.sel.r1, m.sel.c1, m.sel.r1, m.sel.c1};
                m.sel_anchor = a;
                m.clicks = 1;
                paint_sel(m, ordered(a, {r, c, r, c}), fx);
                i += mv->seq.size();
                continue;
            }
            if (rest.starts_with("\r")) {  // ↵: copy it (and the key isn't the program's)
                m.selecting = true;
                finish_selection(m, fx);
                fx.out += clear_selection(m);
                ++i;
                continue;
            }
        }
        // Focus reports (CSI I / CSI O): zero asks for them while it lends the
        // terminal the mouse -- coming back to this window (a click into it,
        // alt-tab) is the moment to take the mouse back. The program gets
        // them only if it asked for them itself.
        if (!m.in_paste && (rest.starts_with("\x1b[I") || rest.starts_with("\x1b[O"))) {
            if (rest[2] == 'O') m.clip_here = false;
            if (rest[2] == 'I' && m.lent && !m.open) {
                take_mouse(m, fx);
                m.lend_back_ms = steady_ms();
            }
            // coming back to this terminal: it's the one in use (another
            // terminal on the window gave the tab its size; now this one does)
            // -- once it stays: alt-tabbing past it shouldn't resize the tab
            if (rest[2] == 'I' && !m.sizing.here && m.sizing.tab == m.tab)
                fx.cmds.push_back(Cmd::after("focus-stays", std::chrono::milliseconds(kFocusStaysMs), FocusStayed{}));
            else if (rest[2] == 'O')
                fx.cmds.push_back(Cmd::cancel("focus-stays"));
            // back from elsewhere -- where a theme is usually changed: ask again
            // (an answer that's the same is no news: tell_colors sends nothing)
            if (rest[2] == 'I' && maya::theme::terminal_answered()) fx.out += maya::theme::terminal_colors_query();
            if (!m.outer.screen().report_focus(rest[2] == 'I').empty()) out.append(rest.substr(0, 3));
            i += 3;
            continue;
        }
        // The classic mouse encoding (ESC [ M Cb Cx Cy), from a terminal with
        // no SGR (the Linux console): the same events, re-said in SGR.
        if (!m.in_paste && m.outer.captured() && rest.starts_with("\x1b[M")) {
            if (rest.size() < 6) {
                m.key_rest.assign(rest);
                break;
            }
            if (const auto ev = classic_mouse(rest.substr(0, 6), m.classic_down)) {
                i += 6;
                live_mouse(m, *ev, out, fx);
                if (m.open) {
                    if (!out.empty()) fx.send(proto::Input{std::exchange(out, {})});
                    return panel_input(m, in.substr(i), fx);
                }
                continue;
            }
        }
        // Mouse reports are always zero's (it holds the mouse in SGR).
        if (!m.in_paste && rest.starts_with("\x1b[<")) {
            const std::size_t len = sgr_report_len(rest);
            if (len == 0) {
                m.key_rest.assign(rest);  // the rest is on its way
                break;
            }
            if (len == std::string_view::npos) {
                i += 3;  // garbage that only looked like a report: never the program's
                continue;
            }
            {
                const auto end = len - 1;
                const auto seq = rest.substr(0, end + 1);
                i += seq.size();
                if (auto ev = parse_sgr_mouse(seq)) {
                    live_mouse(m, *ev, out, fx);
                    if (m.open) {
                        if (!out.empty()) fx.send(proto::Input{std::exchange(out, {})});
                        return panel_input(m, in.substr(i), fx);
                    }
                }
                continue;
            }
        }
        if (!m.in_paste) {
            if (const std::size_t n = keys::match_prefix(rest, m.prefix)) {
                // A zero runs in this tab (you ssh'd to a machine running zero): the prefix is its.
                // Pressed twice, it's ours -- the outer zero's menu. So the
                // first is held a moment: a second prefix makes it ours; any
                // other key (or a pause) and it goes on to the inner zero,
                // with the key. Nothing is sent that has to be taken back.
                if (const auto* t = current_tab(m); t && t->nested && !m.nested_held) {
                    keystroke();
                    m.nested_held = std::string(rest.substr(0, n));
                    i += n;
                    fx.cmds.push_back(Cmd::after("nested", std::chrono::milliseconds(400), Recapture{~0ull - (++m.nested_gen & 0xffff)}));
                    continue;
                }
                m.nested_held.reset();  // the second prefix: ours
                i += n;
                m.armed = true;
                keystroke();
                draw_bar(m, fx);  // the bar turns into the menu of keys (and they're clickable)
                continue;
            }
        }
        keystroke();
        out.push_back(in[i++]);
    }
    if (!out.empty()) fx.send(proto::Input{std::move(out)});
}

// ── terminal replies: never typing ──────────────────────────────────────────────────────────────────
//
// A terminal answers questions with escape sequences no key sends: OSC
// replies (ESC ] n ; ... BEL|ST: colours, clipboard), DCS replies (ESC P ...
// ST: XTVERSION, DECRQSS) and private-marker reports (ESC [ ? ... : DA1,
// DECRPM, kitty's flags). They can come late -- answers to zero's own
// questions, or to those of a program that asked and left (a TUI that gave
// up waiting) -- and then they'd be typed into the shell, or, half arrived,
// hold up every key behind them. So they're taken out of the input first,
// whenever they come. What's held as a reply's start and never finishes is
// let through after a moment: it was Alt+] or Esc P after all.

/// A graphics answer that is about zero's own questions: the probe, or a picture it sent.
static bool zero_graphics_id(int id) {
    return id == maya::replies::kGraphicsProbeId || (id >= 0 && static_cast<std::uint32_t>(id) >= proto::kPictureIdBase);
}

/// An OSC 10 / 11 / 4 answer (`ESC ] 11 ; rgb:… ST`): this terminal's own
/// colours, which zero asks for at attach. maya keeps them. True if it was one.
static bool take_color_answer(std::string_view r) {
    if (r.size() < 4 || r[1] != ']') return false;
    std::string_view body = r.substr(2);
    if (body.ends_with('\a')) body.remove_suffix(1);
    else if (body.ends_with("\x1b\\")) body.remove_suffix(2);
    return maya::theme::take_color_reply(body);
}

/// The server hears what this terminal's colours are (once known, and again
/// when they change): a program in a tab that asks is told them, not a
/// scheme the server made up -- so its fades and tints land on YOUR background.
void tell_colors(Model& m, Fx& fx) {
    const auto& tc = maya::theme::terminal_colors();
    if (tc.generation == m.colors_told || !tc.have_fgbg || m.asking.on) return;  // (asking: Hello goes first)
    m.colors_told = tc.generation;
    const auto rgb = [](maya::LitColor c) {
        return (static_cast<std::uint32_t>(c.r()) << 16) | (static_cast<std::uint32_t>(c.g()) << 8) | c.b();
    };
    proto::Colors c{rgb(tc.fg), rgb(tc.bg), std::vector<std::uint32_t>(16, proto::kNoRgb)};
    for (int k = 0; k < 16; ++k)
        if (tc.have_palette & (1u << k)) c.palette[static_cast<std::size_t>(k)] = rgb(tc.palette[k]);
    fx.send(std::move(c));
}

/// DECRQM's answer: the terminal knows the mode, and it can be on.
static bool says_yes(int value) { return value == 1 || value == 2 || value == 3; }

/// Take every complete reply out of `in`; an incomplete one at the end is
/// held (and let through by ReplyFlush if it never finishes).
void strip_replies(Model& m, std::string& in, Fx& fx) {
    std::string out;
    std::size_t i = 0;
    while (i < in.size()) {
        const auto e = in.find('\x1b', i);
        if (e == std::string::npos) {
            out.append(in, i, std::string::npos);
            break;
        }
        out.append(in, i, e - i);
        const std::string_view rest = std::string_view(in).substr(e);
        const std::size_t n = clip_reply_open(m, rest) ? 0 : maya::replies::reply_length(rest);
        if (n == 0) {  // a reply's start, the rest on its way
            m.reply_hold.assign(rest);
            fx.cmds.push_back(Cmd::after("reply", kReplyWait, ReplyFlush{++m.reply_gen}));
            in = std::move(out);
            return;
        }
        if (n == maya::replies::kNotAReply) {
            out += '\x1b';
            i = e + 1;
            continue;
        }
        // a late "yes" to passive mouse tracking still counts
        const auto said = maya::replies::decode(rest.substr(0, n));
        if (ui::colors_256() && (says_truecolor(rest.substr(0, n)) || truecolor_by_name(said.version))) {  // (its answer came late, a slow line: it does draw 24-bit)
            ui::set_colors_256(false);
            fx.send(look(m));
            fx.send(proto::Redraw{});
            draw_bar(m, fx);
        }
        if (said.kind == maya::replies::Reply::Kind::other && take_color_answer(rest.substr(0, n))) {  // (a late one, or after a change)
            tell_colors(m, fx);
            i = e + n;
            continue;
        }
        if (said.kind == maya::replies::Reply::Kind::other && clip_reply(m, rest.substr(0, n), fx)) {
            i = e + n;
            continue;
        }
        if (said.kind == maya::replies::Reply::Kind::mode && said.mode == 5522) m.term_clip = says_yes(said.mode_value);
        if (said.kind == maya::replies::Reply::Kind::graphics && !zero_graphics_id(said.mode)) {
            out.append(rest.substr(0, n));  // (a program's own question, answered by the terminal that shows its pictures: the program's)
            i = e + n;
            continue;
        }
        if (said.kind == maya::replies::Reply::Kind::graphics && said.mode >= 0 && static_cast<std::uint32_t>(said.mode) >= proto::kPictureIdBase &&
            said.mode_value == 0)
            fx.send(proto::PictureLost{static_cast<std::uint32_t>(said.mode)});  // (a picture of ours the terminal turned away)
        if (said.kind == maya::replies::Reply::Kind::mode && said.mode == 2029 && (said.mode_value == 1 || said.mode_value == 2) &&
            !m.outer.passive_mouse() && !std::getenv("ZERO_NO_PASSIVE_MOUSE") && !m.asking.on) {
            m.outer.set_passive(true);
            fx.out += m.outer.refresh_capture();
        }
        i = e + n;
    }
    in = std::move(out);
}

// ── attaching: settled on the terminal's answers, in the loop ─────────────────────────────────

/// The cursor report is in: every answer before it is too (replies come in
/// order, and the cursor question went last).
bool attach_answered(const Model& m) {
    const std::string& g = m.asking.got;
    int cursors = 0;
    for (std::size_t r = g.find('\x1b'); r != g.npos; r = g.find('\x1b', r + 1)) {
        const std::size_t n = maya::replies::reply_length(std::string_view(g).substr(r), true);
        if (n && n != maya::replies::kNotAReply && maya::replies::decode(std::string_view(g).substr(r, n)).kind == maya::replies::Reply::Kind::cursor)
            if (++cursors >= m.asking.cprs) return true;
    }
    return false;
}

/// Take the terminal, on what it said: the cursor row (inline, the window
/// starts there), XTVERSION (which terminal), DECRQM 2029 / 1006 (how to
/// hold the mouse). Then ask for the window. What was typed meanwhile goes
/// on, in order, once the window is there.
void attach_settle(Model& m, Fx& fx) {
    auto& a = m.asking;
    a.on = false;
    const std::string got = std::exchange(a.got, {});
    std::string g;  // what isn't an answer: typed while we connected
    std::string version;
    int passive = 0, sgr = -1, row = -1, col = -1, cursors = 0, probe_cells = -1;
    bool kitty = false, clusters = false, truecolor = false;
    for (std::size_t i = 0; i < got.size();) {
        const std::size_t n = got[i] == '\x1b' ? maya::replies::reply_length(std::string_view(got).substr(i), cursors < a.cprs) : maya::replies::kNotAReply;
        if (n == 0 || n == maya::replies::kNotAReply) {
            g += got[i++];
            continue;
        }
        using K = maya::replies::Reply::Kind;
        const auto said = maya::replies::decode(std::string_view(got).substr(i, n));
        if (said.kind == K::other && take_color_answer(std::string_view(got).substr(i, n))) {  // (its colours: told to the server after Hello)
            i += n;
            continue;
        }
        if (said.kind == K::other && says_truecolor(std::string_view(got).substr(i, n))) {  // (the pen read back with a 24-bit colour in it)
            truecolor = true;
            i += n;
            continue;
        }
        if (said.kind == K::version) version = said.version;
        if (said.kind == K::mode && said.mode == 2029) passive = said.mode_value == 1 || said.mode_value == 2 ? said.mode_value : 0;
        if (said.kind == K::mode && said.mode == 5522) m.term_clip = says_yes(said.mode_value);
        if (said.kind == K::mode && said.mode == 1006) sgr = said.mode_value;
        if (said.kind == K::mode && said.mode == 2027) clusters = said.mode_value == 1 || said.mode_value == 3;  // (already on, or always: it draws clusters whole)
        if (said.kind == K::graphics && said.mode == maya::replies::kGraphicsProbeId) kitty = said.mode_value == 1;
        if (said.kind == K::cursor && ++cursors == 2) {  // (the cluster probe's far end)
            if (said.row == row && said.col >= col) probe_cells = said.col - col;
        } else if (said.kind == K::cursor) {
            row = said.row;
            col = said.col;
            m.answers_cursor = true;  // (a resize asks it again: resize_told)
        }
        if (said.kind == K::other || (said.kind == K::graphics && !zero_graphics_id(said.mode)))
            g.append(got, i, n);  // (someone else's answer: strip_replies below)
        i += n;
    }
    if (cursors >= a.cprs) m.late_cpr_until = 0;
    else m.late_cpr_more = a.cprs - cursors - 1;  // (the rest of them may still come: they aren't typing)
    const proto::Size full = a.full;
    const bool fs = m.settings.fullscreen();
    int cursor = row > 0 ? std::clamp(row - 1, 0, full.rows - 1) : full.rows - 1;
    // Back after an upgrade: the screen is as it was -- nothing may scroll it
    // (the cursor is on the program's rows, above the bar, as zero left it).
    if (m.resume) cursor = std::min(cursor, full.rows - 2);
    std::string setup = m.outer.attach(full, cursor, fs, m.resume);
    // The mouse, as this terminal can do it best (docs/inline-mouse.md)
    const char* term_env = std::getenv("TERM");
    const char* term_program = std::getenv("TERM_PROGRAM");
    // COLORTERM doesn't cross ssh: what the terminal just showed it can do counts
    ui::set_colors_256(!truecolor && !kitty && !truecolor_by_name(version) &&
                       ui::wants_256(term_program ? term_program : "", a.hello.colorterm, term_env ? term_env : "",
                                     std::getenv("SSH_CONNECTION") || std::getenv("SSH_TTY")));
    const bool console = term_env && (std::string_view(term_env) == "linux" || std::string_view(term_env).starts_with("linux-"));
    m.outer.set_mouse_protocol(passive != 0 && !std::getenv("ZERO_NO_PASSIVE_MOUSE"), console || sgr == 0);
    // inline: the rows above the cursor are the terminal's (your prompt, what
    // ran before). zero leaves them be; output pushes them up.
    if (!fs) m.outer.set_foreign(m.resume ? std::min(m.resume_keep, full.rows - 1) : m.outer.screen().cursor().row.get());
    setup += "\x1b]7777;zero;on\x1b\\";  // a zero outside us (we're in one of its tabs, over ssh): steps aside
    m.outer.set_pinned(m.settings.pinned());
    if (m.settings.mouse()) setup += m.outer.set_capture(true);  // the bar is clickable from the start
    // focus reports, always: coming back to this terminal makes it the one in
    // use (another on the same window may have the tab's size). zero filters them.
    setup += "\x1b[?1004h";
    fx.out += setup;
    // (what came with the answers: a late reply from whoever ran here before
    // zero isn't typing either)
    strip_replies(m, g, fx);  // (a reply cut in two by the read stays held: its end, or ReplyFlush, follows)
    m.key_rest = std::exchange(m.typed_hold, {}) + std::move(g);  // typed while we connected (or while the zero before restarted): it goes first, once the window is there (Attached)
    // the window, sized for what's left above the bar
    a.hello.size = m.outer.program_size();
    a.hello.cursor_row = fs ? -1 : m.outer.screen().cursor().row.get();
    if (m.resume) {
        a.hello.resume = true;
        a.hello.keep_rows = m.resume_keep;
        a.hello.in_use = m.resume_in_use;
        a.hello.tab_at = m.resume_tab;
    }
    fx.send(std::move(a.hello));
    m.kitty = kitty;
    if (probe_cells >= 0) clusters = probe_cells == 2;  // (measured: a family emoji took two cells, or more -- or the cluster wrapped)
    if (const char* force = std::getenv("ZERO_CLUSTERS")) clusters = std::string_view(force) == "1";  // (the terminal's say-so, overruled)
    glyph::set_clusters(clusters);
    send_pixels(m, fx);
    fx.send(look(m));
    tell_colors(m, fx);
    fx.send(proto::List{});
    fx.cmds.push_back(Cmd::cancel("probe-end"));
}

/// Program output, live: pass it through the outer terminal, redraw the bar
/// if the program wrote over it.
void program_output(Model& m, std::string_view bytes, Fx& fx) {
    if (m.resize_wait.queries > 0) {  // a resize is being measured: after the answer (a moment)
        m.held_output.append(bytes);
        return;
    }
    const bool screen_came = std::exchange(m.hist_unseen, false);
    // Mid-frame (the program began a synchronized update and hasn't ended
    // it): let it finish, or the terminal would sit frozen behind the menu.
    if ((m.open || m.history) && m.outer.screen().sync_active() && !m.outer.covered()) {
        fx.out += m.outer.program(bytes);
        if (!m.outer.screen().sync_active()) {  // done: the menu goes back on top
            if (m.open) draw(m, fx);
        }
        if (screen_came && m.history) refresh_history(m, fx, true);
        return;
    }
    if (m.open || m.history) {  // the program's rows are covered: keep it for later
        const bool first = !held_any(m);
        if (!m.held_lost) m.held_output.append(bytes);
        if (m.history && !m.open) {  // the view stays on what you read; what's new flows in below it
            if (first) draw_history(m, fx, false);  // "● new output ↓"
            refresh_history(m, fx, true);
        }
        if (m.held_output.size() > kMaxHeld) {  // don't sit on megabytes: drop them, and draw the screen again from the server when it shows
            m.held_output.clear();
            m.held_output.shrink_to_fit();
            m.held_lost = true;
        }
        return;
    }
    if (m.selected_any || m.selecting || m.link) {
        // zero's paint comes off before the output reaches the terminal (what
        // scrolls into its scrollback is the program's text, never zero's
        // highlight), and goes back on after, where the text went
        fx.out += unlink(m);
        if (m.selected_any) fx.out += m.outer.ui_begin() + m.outer.restore_rows(m.sel.r0, m.sel.r1) + m.outer.ui_end();
        fx.out += m.outer.program(bytes);
        keep_selection(m, fx);
    } else {
        m.outer.program_into(fx.out, bytes);
    }
    if (m.outer.bar_damaged()) draw_bar(m, fx, false);  // (moved or written over: what it says is the same)
}

}  // namespace zero::client::detail
