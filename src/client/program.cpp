// The client's pure logic: each message, and what it does (the helpers
// are in program_*.cpp, declared in program_detail.hpp).

#include <charconv>
#include "program_detail.hpp"

namespace zero::client {

using namespace detail;

// ── update ────────────────────────────────────────────────────────────────────────

Cmd Client::update(Model& m, ProbeEnd) {
    Fx fx;
    if (m.asking.on) attach_settle(m, fx);  // a terminal that didn't answer everything: go with what it said
    return fx.done(m);
}

/// What looked like a reply's start never finished: it was typing. On it goes.
Cmd Client::update(Model& m, ReplyFlush r) {
    if (r.gen != m.reply_gen || m.reply_hold.empty()) return Cmd::none();
    std::string held = std::exchange(m.reply_hold, {});
    // (as if it came now, minus the check that held it)
    Fx fx;
    m.key_rest += held;
    fx.cmds.push_back(Cmd::after("esc", std::chrono::milliseconds(1), EscTimeout{}));
    return fx.done(m);
}

void resize_told(Model& m, int row, Fx& fx);

Cmd Client::update(Model& m, Stdin s) {
    sys::lat("c.key");
    m.now_ms = s.now_ms;
    Fx fx;
    // After an inline resize, the terminal's answer to "where's the cursor?"
    // (ESC [ row ; col R): zero's, not typing. The last one counts.
    if (m.resize_wait.queries > 0 && !m.key_rest.empty() && m.key_rest.starts_with("\x1b[")) s.bytes.insert(0, std::exchange(m.key_rest, {}));  // (a reply cut in two by the read: the start was held)
    for (std::size_t at = 0; m.resize_wait.queries > 0 && (at = s.bytes.find("\x1b[", at)) != std::string::npos;) {
        std::size_t j = at + 2, semi = 0;
        while (j < s.bytes.size() && (std::isdigit(static_cast<unsigned char>(s.bytes[j])) || s.bytes[j] == ';')) semi += s.bytes[j++] == ';';
        if (j >= s.bytes.size() || s.bytes[j] != 'R' || semi != 1 || j == at + 2) {
            at += 2;
            continue;
        }
        int row = 0;
        (void)std::from_chars(s.bytes.data() + at + 2, s.bytes.data() + j, row);  // (the digits up to the ';': a long run is no overflow)
        m.resize_wait.answered_row = row - 1;
        s.bytes.erase(at, j + 1 - at);
        if (--m.resize_wait.queries == 0) resize_told(m, m.resize_wait.answered_row, fx);
    }
    if (s.bytes.empty()) return fx.done(m);
    if (!m.restarting.empty()) {  // the server's restarting: the new zero here takes these
        // (hex in an environment variable across the exec: a long paste would
        // make it too big to exec at all, and the window would be lost)
        if (m.typed_hold.size() < 16384) m.typed_hold.append(s.bytes, 0, 16384 - m.typed_hold.size());
        return fx.done(m);
    }
    if (m.asking.on) {  // attaching: the terminal's answers (and anything typed meanwhile)
        m.asking.got += s.bytes;
        if (attach_answered(m)) attach_settle(m, fx);
        return fx.done(m);
    }
    // replies first: whatever a terminal answers, it isn't typing (a paste is
    // the user's, whatever it holds: left alone)
    if (!m.reply_hold.empty()) {
        s.bytes = std::exchange(m.reply_hold, {}) + s.bytes;
        fx.cmds.push_back(Cmd::cancel("reply"));
    }
    if (!m.in_paste && s.bytes.find("\x1b[200~") == std::string::npos) strip_replies(m, s.bytes, fx);
    if (s.bytes.empty()) return fx.done(m);
    note_paste_key(m, s.bytes);
    if (m.open) {
        panel_input(m, s.bytes, fx);
    } else if (m.history) {
        std::string rest;
        scroll_input(m, s.bytes, fx, rest);
        if (!rest.empty()) live_input(m, rest, fx);
    } else {
        live_input(m, s.bytes, fx);
    }
    sync_mouse(m, fx);  // (a drag ended, the menu closed, ⌃A came and went)
    if (!m.key_rest.empty()) {
        // A lone ESC is the Esc key unless more follows at once; a half
        // sequence (ESC [ 9...) is surely more on its way, over ssh too.
        using namespace std::chrono_literals;
        // A lone ESC is the Esc key unless more follows at once. The rest of
        // a sequence already begun is surely on its way -- over ssh it can
        // lag: give it time (a mouse report the most: it is never typing).
        const auto wait = m.key_rest.size() == 1 ? 25ms : m.key_rest.starts_with("\x1b[<") ? 1000ms : 400ms;
        fx.cmds.push_back(Cmd::after("esc", wait, EscTimeout{}));
    }
    return fx.done(m);
}

Cmd Client::update(Model& m, EscTimeout) {
    Fx fx;
    if (m.key_rest.empty()) return Cmd::none();
    if (!m.open) {
        if (m.armed || m.confirm_tab) {  // ⌃A then Esc, or Esc to the bar's question (or a sequence that never finished): never mind
            if (m.key_rest.starts_with("\x1b[<")) {
                m.mouse_tail_until = m.now_ms + 3000;
                m.mouse_tail_fields = 3 - static_cast<int>(std::ranges::count(m.key_rest, ';'));
            }
            m.key_rest.clear();
            m.armed = false;
            m.confirm_tab = 0;
            if (std::exchange(m.picking_frame, false)) fx.send(proto::ShowNumbers{false});  // (⌃A w, then esc: the labels go)
            draw_bar(m, fx);
            return fx.done(m);
        }
        // live: a half sequence that never completed; give the program what it was
        std::string rest = std::exchange(m.key_rest, {});
        if (rest.starts_with("\x1b[<")) {
            // dropped: should its tail turn up, it isn't typing either. The
            // start had some of the b;x;y fields: the tail has the rest.
            m.mouse_tail_until = m.now_ms + 3000;
            m.mouse_tail_fields = 3 - static_cast<int>(std::ranges::count(rest, ';'));
        } else {
            fx.send(proto::Input{std::move(rest)});
        }
        return fx.done(m);
    }
    // The panel: a lone ESC is the Esc key; a sequence that never finished
    // (half an arrow over a slow link, half a mouse report) is dropped --
    // its pieces must not become keys ('[', '1' would pick tab 1).
    if (m.in_paste) return fx.done(m);  // (half a paste's end marker: still text, and still awaited)
    std::string held = std::exchange(m.key_rest, {});
    if (held == "\x1b") {
        panel_key(m, Key{.special = Special::escape}, fx);
    } else if (held.starts_with("\x1b[<")) {
        m.mouse_tail_until = m.now_ms + 3000;
        m.mouse_tail_fields = 3 - static_cast<int>(std::ranges::count(held, ';'));
    } else if (!held.starts_with("\x1b")) {
        std::string rest;
        for (const Key& k : keys::decode(held, rest, true)) {
            panel_key(m, k, fx);
            if (!m.open) break;
        }
    }
    return fx.done(m);
}

Cmd Client::update(Model& m, Tick) {
    Fx fx;
    if (!m.toast.empty()) {
        m.toast.clear();
        draw_bar(m, fx);
        if (m.open) fx.out += "\x1b[?25l";
    }
    return fx.done(m);
}

Cmd Client::update(Model& m, FocusStayed) {
    Fx fx;
    if (!m.sizing.here && m.sizing.tab == m.tab) fx.send(proto::Typed{});
    return fx.done(m);
}

Cmd Client::update(Model& m, Recapture r) {
    Fx fx;
    if (r.gen > ~0ull - 0x10000) {  // a held prefix, alone: it was the inner zero's
        if (m.nested_held && r.gen == ~0ull - (m.nested_gen & 0xffff)) fx.send(proto::Input{*std::exchange(m.nested_held, std::nullopt)});
        return fx.done(m);
    }
    if (r.gen == m.lend_gen && m.lent && !m.open) {
        take_mouse(m, fx);
        m.lend_back_ms = steady_ms();  // (a wheel right now: you're still scrolling)
        m.lend_timed_out = true;
    }
    return fx.done(m);
}

/// Every second: zero.vibe, watched.
Cmd Client::update(Model& m, ConfigCheck) {
    Fx fx;
    fx.cmds.push_back(Cmd::after("config", std::chrono::milliseconds(1000), ConfigCheck{}));
    read_config(m, fx);
    return fx.done(m);
}

/// A lone click on the history, and no second one followed: back to live.
Cmd Client::update(Model& m, ClickEnd c) {
    Fx fx;
    if (c.gen == m.hclick_gen && m.history && !m.open && !m.find_typing) end_scroll(m, fx);
    return fx.done(m);
}

/// The last view asked for because of output was a moment ago: more came since?
Cmd Client::update(Model& m, HistoryAgain) {
    Fx fx;
    m.hist_paced = false;
    if (m.history && m.hist_stale) refresh_history(m, fx, true);
    return fx.done(m);
}

/// While the menu shows a command running, every second, so its timer
/// counts; and the bar when output stops (its spinners stop with it).
Cmd Client::update(Model& m, Pulse p) {
    Fx fx;
    if (p.menu) {
        if (m.open && menu_timing(m)) {
            draw(m, fx);
            schedule_menu_tick(m, fx);
        }
        return fx.done(m);
    }
    if (p.bar) {  // output stopped: the spinners stop with it
        draw_bar(m, fx);
        if (m.open) fx.out += "\x1b[?25l";
    }
    return fx.done(m);
}

/// A bare `zero` resumed (or made) one window; if others are waiting in
/// the background, open the list on them: pick one, or carry on. Once the
/// window's first repaint is on screen (else the repaint would cover it).
void offer_waiting(Model& m, Fx& fx) {
    m.welcome = false;
    if (!m.tour_path.empty() && !m.open) {  // the first zero ever: every key, once
        fx.cmds.emplace_back(Remember{std::exchange(m.tour_path, {}), "the help screen was shown\n"});
        open_panel(m, fx, PanelMode::keys);
        return;
    }
    int waiting = 0;
    for (const auto& w : m.windows.list) waiting += w.id != m.window && w.clients == 0;
    if (waiting > 0 && !m.open) {
        open_panel(m, fx);
        const std::string more = std::to_string(waiting) + (waiting == 1 ? " more window waiting" : " more windows waiting");
        toast(m, m.toast.starts_with("resumed ") ? m.toast + " · " + more : more, fx);  // (after what happened while you were away)
    }
}

Cmd Client::update(Model& m, FromServer f) {
    sys::lat("c.msg");
    m.now_ms = f.now_ms;
    Fx fx;
    std::visit(
        [&]<class T>(T& msg) {
            if constexpr (std::is_same_v<T, proto::Output>) {
                program_output(m, msg.bytes, fx);
                if (m.resize_wait.queries > 0 && m.held_output.size() > kMaxHeld) {  // (waiting on a terminal that won't say: not for megabytes)
                    m.late_cpr_until = m.now_ms + 3000;
                    m.late_cpr_more = m.resize_wait.queries - 1;  // (one per question asked)
                    resize_told(m, -1, fx);
                }
                if (!m.painted && m.window && !m.outer.screen().sync_active()) {
                    m.painted = true;  // the window is on screen: now it can be offered over
                    if ((m.welcome && !m.windows.list.empty()) || !m.tour_path.empty()) offer_waiting(m, fx);
                }
            } else if constexpr (std::is_same_v<T, proto::Sizing>) {
                static constexpr std::string_view kElsewhere = "another terminal is in use: the tab has its size · type here to take it back";
                const bool was_here = m.sizing.here || m.sizing.tab != msg.tab;
                m.sizing = msg;
                if (msg.tab == m.tab && was_here && !msg.here) {
                    toast(m, std::string(kElsewhere), fx);
                } else {
                    if (msg.here && m.toast == kElsewhere) m.toast.clear();  // (it has this terminal's size again: no longer so)
                    if (!m.open) draw_bar(m, fx, true, false);
                }
                if (msg.here && m.history && !m.open && m.hist_stale) refresh_history(m, fx, true);
            } else if constexpr (std::is_same_v<T, proto::Restarting>) {
                if (msg.exe.empty()) {  // it couldn't: carry on, and what was typed meanwhile goes on
                    m.restarting.clear();
                    if (!m.typed_hold.empty()) live_input(m, std::exchange(m.typed_hold, {}), fx);
                    return;
                }
                // The server restarts as a new zero: put the screen as the
                // program has it (no menu, no history view over it), send what's
                // left, and hold the keys -- the zero that comes up here takes them.
                m.restarting = msg.exe;
                m.restart_in_use = msg.in_use;
                m.restart_tab = msg.tab_at;
                if (m.open) close_panel(m, fx);
                close_scroll(m, fx);
                settle_input(m, fx);
                fx.out += clear_selection(m);
                if (!m.key_rest.empty()) m.typed_hold += std::exchange(m.key_rest, {});
                toast(m, "↻ restarting zero · nothing is lost", fx);
                fx.send(proto::RestartReady{});
            } else if constexpr (std::is_same_v<T, proto::TabShape>) {
                // the tab shown gained or lost frames: a split fills the terminal screen,
                // one frame is inline again (its repaint follows)
                if (msg.tab != m.tab || msg.split == m.split) return;
                if (m.open) close_panel(m, fx);
                m.split = msg.split;
                m.hist_others.clear();
                ensure_mode(m, fx);
            } else if constexpr (std::is_same_v<T, proto::Attached>) {
                const bool other_window = m.window && m.window != msg.window;
                if (msg.tab != m.tab) {
                    // Another tab: the old one's history view, held output and
                    // selection are about a screen that's going away (the
                    // resync that follows repaints everything).
                    switch_places(m, m.tab);
                    m.selected_any = m.selecting = false;
                    m.link.reset();  // (the new tab's repaint covers both)
                    settle_input(m, fx);
                    if (!m.open) m.held_output.clear(), m.held_lost = false;
                }
                m.window = msg.window;
                m.window_name = msg.name;
                m.tab = msg.tab;
                m.split = msg.split;
                ensure_mode(m, fx);  // before its screen arrives
                maya::platform::set_env("ZERO_RECONNECTS", "");  // connected: a later loss gets fresh tries
                if (!m.key_rest.empty() && !m.open) live_input(m, "", fx);  // keys typed while we connected
                m.outer.reset_tab();
                return_to_place(m, fx);
                if (!m.clock_started) {
                    m.clock_started = true;
                    fx.cmds.push_back(Cmd::after("config", std::chrono::milliseconds(1000), ConfigCheck{}));  // zero.vibe, watched
                }
                if (msg.own) m.welcome = false;  // this terminal returned to a window it has seen before; keep the screen clear
                if (m.resume) {  // back after an upgrade, in place: say so, once
                    m.resume = false;
                    m.welcome = false;
                    const bool upgraded = !m.resumed_from.empty() && !m.version.empty() && m.resumed_from != m.version;
                    toast(m, upgraded ? "zero " + m.resumed_from + " → " + m.version + " · restarted, nothing lost" : "zero restarted · nothing lost", fx);
                } else if (other_window) toast(m, "window " + msg.name, fx);
                else draw_bar(m, fx);
            } else if constexpr (std::is_same_v<T, proto::Windows>) {
                {  // tabs with output nobody was watching, lately: their spinners turn
                    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::system_clock::now().time_since_epoch()).count();
                    std::map<std::uint32_t, std::int64_t> heard;
                    bool live = false;
                    for (auto& w : msg.list)
                        for (auto& t : w.tabs) {
                            if (t.running && !t.command.empty() && t.took_ms > 0) t.started_ms = now - t.took_ms;  // its timer, on our clock
                            if (t.quiet_ms >= 0 && t.id != m.tab) {
                                heard[t.id] = now - t.quiet_ms;  // on our clock
                                live = live || t.quiet_ms < ui::kLiveMs;
                            }
                        }
                    m.heard = std::move(heard);
                    if (live)  // redraw once it's gone quiet, so the spinner stops (keyed: one timer)
                        fx.cmds.push_back(Cmd::after("bar-live", std::chrono::milliseconds(ui::kLiveMs + 60), Pulse{0, false, true}));
                }
                const RowId on = row_id(m, m.selected);  // (the row you're on, wherever it moves)
                const bool on_new = m.open && m.selected > 0 && m.selected >= item_count(m);
                m.windows = std::move(msg);
                relabel(m);
                follow_rows(m, on, on_new, fx);
                // tabs that are gone: what this terminal remembered of them, too
                {
                    std::vector<std::uint32_t> alive;
                    for (const auto& w : m.windows.list)
                        for (const auto& t : w.tabs) alive.push_back(t.id);
                    std::ranges::sort(alive);
                    std::erase_if(m.seen, [&](const auto& kv) { return !std::ranges::binary_search(alive, kv.first); });
                    std::erase_if(m.hist_left, [&](const auto& kv) { return !std::ranges::binary_search(alive, kv.first); });
                }
                if (const auto* w = my_window(m))
                    for (const auto& t : w->tabs)
                        if (t.id == m.tab) m.seen[t.id] = t.active_ms;
                if (m.open && m.windows.list.empty()) close_panel(m, fx);
                schedule_menu_tick(m, fx);  // (keyed: one timer, however often the list comes)
                if (m.welcome && m.window && m.painted) offer_waiting(m, fx);
                if (m.open) draw(m, fx);
                else draw_bar(m, fx, true, false);
            } else if constexpr (std::is_same_v<T, proto::TabsChanged>) {
                // A few tabs' activity: just them, in place (O(what changed)).
                // Their place, name and label stay as the last full list said.
                const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                bool live = false, mine = false;
                for (auto& c : msg.tabs) {
                    for (auto& w : m.windows.list) {
                        const auto tab = std::ranges::find(w.tabs, c.id, &proto::TabInfo::id);
                        if (tab == w.tabs.end()) continue;
                        if (c.running && !c.command.empty() && c.took_ms > 0) c.started_ms = now - c.took_ms;
                        if (c.quiet_ms >= 0 && c.id != m.tab) {
                            m.heard[c.id] = now - c.quiet_ms;
                            live = live || c.quiet_ms < ui::kLiveMs;
                        }
                        {
                            c.label = std::move(tab->label);  // (disambiguated with the window's others: kept)
                            if (c.screen.rows.empty() && !m.open) c.screen = {};
                            else if (c.screen.rows.empty()) c.screen = std::move(tab->screen);
                            *tab = std::move(c);
                        }
                        w.active_ms = std::max(w.active_ms, c.active_ms);
                        mine = mine || w.id == m.window;
                        break;
                    }
                }
                if (live) fx.cmds.push_back(Cmd::after("bar-live", std::chrono::milliseconds(ui::kLiveMs + 60), Pulse{0, false, true}));
                if (m.open) draw(m, fx);
                else if (mine) draw_bar(m, fx, true, false);
            } else if constexpr (std::is_same_v<T, proto::Notice>) {
                if (msg.level != proto::Level::info && m.settings.notify())
                    fx.out += osc_notify(m, msg.where.empty() ? "zero" : "zero · " + msg.where, msg.text);
                toast(m, msg.text, fx);
            } else if constexpr (std::is_same_v<T, proto::ClipAsk>) {
                clip_ask(m, std::move(msg), fx);
            } else if constexpr (std::is_same_v<T, proto::ClipPut>) {
                clip_put(m, msg, fx);
            } else if constexpr (std::is_same_v<T, proto::Wheel>) {
                if (m.outer.fullscreen() && !m.open) wheel_frame(m, msg.of, msg.delta, fx);
            } else if constexpr (std::is_same_v<T, proto::FrameSelect>) {
                // the press in that frame selects: from where it was, to where the pointer is now
                if (!m.split || m.open || m.history || msg.seq != m.frame_seq || !(m.frame_down || m.frame_up) || msg.w <= 0 || msg.h <= 0) return;
                const bool released = m.frame_up;
                m.frame_up = false;
                const int right = msg.x + msg.w - 1;
                m.frame_top = msg.y;
                m.frame_bottom = std::min(msg.y + msg.h - 1, m.outer.program_size().rows - 1);
                const int r = std::clamp(m.frame_py, m.frame_top, m.frame_bottom), c = std::clamp(m.frame_px, msg.x, right);
                m.sel_anchor = {r, c, r, c, m.sel_anchor.block && m.clicks == 1, msg.x, right};
                m.sel_pushed = m.outer.pushed_rows();
                m.selecting = true;
                m.sel_moved = false;
                m.frame_down = false;
                if (m.clicks > 1) {  // a word (double) or the pane's line (triple), never past its edges
                    Outer::Span u = m.clicks == 2 ? unit_at(m, r, c) : Outer::Span{r, msg.x, r, right};
                    u.c0 = std::clamp(u.c0, msg.x, right);
                    u.c1 = std::clamp(u.c1, msg.x, right);
                    u.r0 = u.r1 = r;
                    u.left = msg.x;
                    u.right = right;
                    paint_sel(m, u, fx);
                }
                if (m.frame_lx != m.frame_px || m.frame_ly != m.frame_py) {  // it moved meanwhile: catch up
                    Mouse ev;
                    ev.b = 32;
                    ev.x = m.frame_lx + 1;
                    ev.y = m.frame_ly + 1;
                    std::string none;
                    live_mouse(m, ev, none, fx);
                }
                if (released) finish_selection(m, fx);  // it was let go already: copy what it took
            } else if constexpr (std::is_same_v<T, proto::HistoryView>) {
                if (!m.history || m.open) return;  // back to live meanwhile
                if (!msg.of) return close_scroll(m, fx);  // the frame read is gone
                if (m.hist_of && msg.of != m.hist_of) {  // asked for before the wheel went to another frame; or that one's, where it is now
                    const auto o = std::ranges::find(m.hist_others, msg.of, &Model::Reading::of);
                    if (o == m.hist_others.end() || o->view || !m.hview || msg.hidden) return;
                    o->off = std::max(0, o->off + static_cast<int>(static_cast<std::int64_t>(msg.pushed - o->pushed)));
                    o->pushed = msg.pushed;
                    o->total = msg.total;
                    o->view = std::move(msg);
                    return draw_history(m, fx, false);
                }
                if (msg.hidden) return close_scroll(m, fx);
                m.hist_inflight = false;
                if (m.hist_unseen) return;  // (the tab's screen first: it asks again)
                if (m.hist_asked_again && reads_apart(m)) {  // (asked for before the tab went to another terminal's size)
                    if (m.hist_moved) refresh_history(m, fx);
                    else m.hist_stale = true;
                    return;
                }
                m.hist_of = msg.of;
                {  // where its frame is (a split tab's); the frames moved: the others' views are of the old layout
                    const bool framed = msg.w > 0 && msg.h > 0;
                    if (m.hview && m.history_in_frame && (msg.x != m.history_x || msg.y != m.history_y || msg.w != m.history_w || msg.h != m.history_h))
                        for (auto& o : m.hist_others) o.view.reset();
                    m.history_in_frame = framed;
                    m.history_x = msg.x;
                    m.history_y = msg.y;
                    m.history_w = msg.w;
                    m.history_h = msg.h;
                }
                // output came since the place was counted, or the tab has another width: the same text
                // is further up, or down -- the view (and its selection) follow it, as native scrollback
                // stays on what you read
                count_from(m, msg.pushed);
                if (m.hview && m.hview->shot.cols != msg.shot.cols) m.hselecting = m.hselected = m.hkeys = false;  // (its lines are cut elsewhere now)
                m.scroll_total = msg.total;
                // the server decides the place only for a search jump, or at the top; otherwise
                // this reply may be older than wheel turns since (their views are on the way)
                if (msg.match >= 0 || msg.missed) m.scroll_off = msg.offset;
                else m.scroll_off = std::min(m.scroll_off, msg.total);
                if (msg.match >= 0 && !msg.missed) m.find_at = msg.match;
                if (m.scroll_off == 0 && m.find.empty() && !m.find_typing) return end_view(m, fx, false);
                // (a split tab this terminal shows a part of: which part changes with what's held, and the frame's place with it)
                if ((std::exchange(m.hist_settle, false) || (m.split && !m.sizing.here)) && held_any(m)) {
                    release_held(m, fx);  // (what's beside the view, or under it, is up to date)
                    m.hist_cv = {};
                    m.pics_hidden = false;  // (it painted them)
                    hide_pictures(m, fx);
                    draw_bar(m, fx);
                    if (m.split && !m.sizing.here)
                        for (auto& o : m.hist_others) {
                            o.view.reset();
                            fx.send(proto::Scroll{o.off, view_rows(m), o.find, 0, o.find_at, o.pushed, true, m.tab, o.of});
                        }
                }
                m.hview = std::move(msg);
                draw_history(m, fx, false);  // (only rows that changed: nothing else paints there while it shows)
                if (m.hist_moved) refresh_history(m, fx);              // scrolled meanwhile
                else if (m.hist_stale) refresh_history(m, fx, true);  // more output came meanwhile
            } else if constexpr (std::is_same_v<T, proto::Follow>) {
                follow_view(m, msg, fx);
            } else if constexpr (std::is_same_v<T, proto::Bye>) {
                settle_input(m, fx);
                if (m.open) close_panel(m, fx);
                std::string bye = fx.out.empty() ? std::string{} : m.outer.frame(std::exchange(fx.out, {}));
                fx.cmds.emplace_back(Farewell{msg.reason, bye + goodbye(m)});
                fx.cmds.push_back(Cmd::quit(0));
            }
        },
        f.msg);
    sync_mouse(m, fx);  // (a program asked for the mouse, or let it go)
    return fx.done(m);
}

Cmd Client::update(Model& m, Winch w) {
    if (m.asking.on) {  // still attaching: the window will be laid out at this size
        if (w.size.cols >= 10 && w.size.rows >= 4) m.asking.full = w.size;
        return Cmd::none();
    }
    if (w.size == m.outer.full() || w.size.cols < 10 || w.size.rows < 4) return Cmd::none();
    Fx fx;
    const bool was_open = m.open;
    if (was_open) m.panel_h = 0;  // the terminal reflowed: the rows it covered are gone, nothing to restore
    // Reading back: fullscreen, the view is laid out again for the new size,
    // on the text it was on. Inline the terminal reflowed what was under it:
    // back to live (the repaint that follows covers its rows).
    const bool reading = m.history && m.outer.fullscreen() && m.hview && m.scroll_off > 0;
    if (!reading) forget_history(m);
    settle_input(m, fx);
    m.selected_any = false;
    m.link.reset();  // (the terminal reflowed: the repaint covers it)
    m.bar_hover = {};
    m.hover = {};
    const bool inline_now = !m.outer.fullscreen() && !m.outer.screen().on_alt_screen();
    // (asked before anything of zero's moves the cursor: where the reflow left
    // it; a terminal that didn't answer at the start isn't asked, nor waited for)
    if (inline_now && m.answers_cursor) fx.out += "\x1b[6n";
    fx.out += m.outer.resize(w.size);
    if (inline_now) {
        // How far the terminal's screen moved against its scrollback: the
        // mirror's measure, checked against where the terminal says its cursor
        // is (resize_told). Output waits for the answer -- a moment.
        m.resize_wait.moved += m.outer.resize_moved();
        m.resize_wait.expect_row = m.outer.resize_row();
        if (!m.answers_cursor) {  // (no answer to wait for: the mirror's measure stands)
            resize_told(m, -1, fx);
            return fx.done(m);
        }
        ++m.resize_wait.queries;
        fx.cmds.push_back(Cmd::after("resize-cpr", std::chrono::milliseconds(300), ResizeAnswer{++m.resize_wait.gen}));
        // nothing of zero's is drawn until the terminal answers: the rows it
        // pulled down are still on screen, and are your scrollback's
        if (was_open) m.panel_cv = {};
        return fx.done(m);
    } else {
        fx.out += m.outer.adopt();  // (before the repaint covers them: up into the scrollback, kept)
        if (held_any(m) && !was_open && !reading) release_held(m, fx);
        fx.send(proto::Resize{m.outer.program_size(), 0});
        send_pixels(m, fx);  // (a font size changes the cell)
        fx.send(proto::Redraw{});
        if (reading) {
            m.hselecting = false;
            m.hist_cv = {};      // (every row, at the new size)
            for (auto& o : m.hist_others) o.view.reset();
            m.history_h = 0;     // (a frame's: the server says its new one)
            m.hist_inflight = m.hist_paced = false;  // (the view on its way is of the old size)
            refresh_history(m, fx, true);
        }
    }
    if (was_open) {
        // The menu stays: settle the bar for the new size, then lay the
        // panel out again (its layout follows the width). The program's
        // repaint waits, like any output while the menu is open.
        // The reflow left pieces of the old panel around: put every row back
        // as the program has it first.
        m.panel_cv = {};
        repin(m);
        fx.out += m.outer.ui_begin() + m.outer.restore_rows(0, m.outer.full().rows - 1) + m.outer.place_bar() + m.outer.ui_end();
        draw(m, fx);
    } else {
        draw_bar(m, fx);
    }
    return fx.done(m);
}

/// After an inline resize: the terminal said where its cursor went (`row`,
/// 0-based; -1: it didn't say). Rows it has over the program's beyond what
/// the mirror counted are your older scrollback, pulled down by the resize:
/// up again. Then what waited, and the server told how far the screen moved
/// -- so its copy moves as far, and its repaint continues your scrollback
/// exactly: not a line lost, not one twice.
void resize_told(Model& m, int row, Fx& fx) {
    auto& rw = m.resize_wait;
    int moved = std::exchange(rw.moved, 0);
    rw.queries = 0;
    const int extra = row < 0 ? 0 : row - rw.expect_row;
    if (extra > 0) fx.out += m.outer.push_up(extra);  // (older lines, pulled down: back up, in order)
    else moved -= extra;                               // (it pushed more than the mirror did)
    fx.out += m.outer.erase_under(extra < 0 ? row : rw.expect_row);  // (the old bar, rewrapped, under the cursor)
    fx.out += m.outer.adopt();  // (rows from before zero: up into the scrollback, before the repaint covers them)
    if (held_any(m) && !m.open && !m.history) release_held(m, fx);
    fx.send(proto::Resize{m.outer.program_size(), static_cast<std::int16_t>(std::clamp(moved, -4096, 4096))});
    send_pixels(m, fx);
    fx.send(proto::Redraw{});
    if (m.open) {  // the menu stays: laid out for the new size, over the program's rows as they are
        m.panel_cv = {};
        repin(m);
        fx.out += m.outer.ui_begin() + m.outer.restore_rows(0, m.outer.full().rows - 1) + m.outer.place_bar() + m.outer.ui_end();
        draw(m, fx);
    } else {
        draw_bar(m, fx);
    }
}

Cmd Client::update(Model& m, ResizeAnswer a) {
    if (m.resize_wait.queries == 0 || a.gen != m.resize_wait.gen) return Cmd::none();
    Fx fx;
    // (should it come after all: not typing. From the clock as it is now --
    // m.now_ms is the last key's or the server's last word, which after a
    // quiet minute is long before this; and one for every question asked)
    m.now_ms = std::max<std::int64_t>(m.now_ms, std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    m.late_cpr_until = m.now_ms + 3000;
    m.late_cpr_more = m.resize_wait.queries - 1;
    resize_told(m, -1, fx);
    return fx.done(m);
}

/// The server went away without saying goodbye (a crash, a kill -9): start
/// it again -- it brings every window back from what it saved -- and reopen
/// this window, right here. A few tries, then give up and say why.
/// Or it restarted as a new zero (Restarting said so): become that zero, in
/// this very terminal, as it is -- not a byte written, nothing given back.
Cmd Client::update(Model& m, ServerLost l) {
    Fx fx;
    if (!m.restarting.empty() && !m.window_name.empty()) {
        std::vector<std::string> argv = {m.restarting, "open", m.window_name};
        if (m.prefix_forced) argv.insert(argv.end(), {"--prefix", std::string(1, m.prefix)});
        // where things stand, for the zero that comes up here
        static constexpr char hex[] = "0123456789abcdef";
        std::string typed;
        for (const unsigned char ch : m.typed_hold) typed += {hex[ch >> 4], hex[ch & 15]};
        maya::platform::set_env("ZERO_RESUME", std::to_string(m.outer.fullscreen() ? 0 : m.outer.foreign()) + " " +
                                                   (m.restart_in_use ? "1" : "0") + " " + (m.version.empty() ? "-" : m.version) + " " +
                                                   (typed.empty() ? "-" : typed) + " " + std::to_string(m.restart_tab));
        maya::platform::set_env("ZERO_RECONNECTS", "");
        fx.cmds.emplace_back(Farewell{{}, {}, std::move(argv), true});
        fx.cmds.push_back(Cmd::quit(0));
        return fx.done(m);
    }
    if (m.open) close_panel(m, fx);
    std::string bye = fx.out.empty() ? std::string{} : m.outer.frame(std::exchange(fx.out, {}));
    int tries = 0;
    if (const char* t = std::getenv("ZERO_RECONNECTS")) tries = std::atoi(t);
    if (tries < 3 && !m.window_name.empty()) {
        maya::platform::set_env("ZERO_RECONNECTS", std::to_string(tries + 1));
        std::vector<std::string> argv = {sys::self_exe(), "open", m.window_name, "--history", "200"};
        if (m.prefix_forced) argv.insert(argv.end(), {"--prefix", std::string(1, m.prefix)});
        fx.cmds.emplace_back(Farewell{"zero stopped unexpectedly · bringing " + m.window_name + " back, with every window",
                                      bye + goodbye(m), std::move(argv)});
        fx.cmds.push_back(Cmd::quit(1));
        return fx.done(m);
    }
    (void)l;  // (what broke is zero's business; what you can do is yours)
    fx.cmds.emplace_back(Farewell{"zero stopped and couldn't bring " + (m.window_name.empty() ? std::string("your windows") : m.window_name) +
                                      " back by itself · run `zero` to try again: what it saved is kept",
                                  bye + goodbye(m)});
    fx.cmds.push_back(Cmd::quit(1));
    return fx.done(m);
}

}  // namespace zero::client
