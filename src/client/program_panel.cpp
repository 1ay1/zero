// The client's pure logic: the panel: its keys, the mouse over it, find anything.

#include "program_detail.hpp"

#include "zero/core/shells.hpp"

namespace zero::client::detail {

// ── the panel ─────────────────────────────────────────────────────────────

/// Unpaint zero's own selection (the program's rows come back as they are).
std::string clear_selection(Model& m) {
    if (!m.selected_any) return {};
    m.selected_any = false;
    m.selecting = false;
    m.sel_text.clear();
    std::string out = m.outer.ui_begin() + m.outer.restore_rows(m.sel.r0, m.sel.r1);
    if (m.link && m.link->span.r0 >= m.sel.r0 && m.link->span.r0 <= m.sel.r1) out += m.outer.paint_link(m.link->span);  // (it was under it)
    return out + m.outer.ui_end();
}

/// OSC 52: put text on the system clipboard (kitty, foot, WezTerm,
/// Ghostty, Alacritty, xterm with allowWindowOps all honour it).
std::string osc52(std::string_view text, bool primary) {
    static constexpr char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out = primary ? "\x1b]52;p;" : "\x1b]52;c;";
    std::size_t i = 0;
    for (; i + 2 < text.size(); i += 3) {
        const unsigned v = (static_cast<unsigned char>(text[i]) << 16) | (static_cast<unsigned char>(text[i + 1]) << 8) |
                           static_cast<unsigned char>(text[i + 2]);
        out += tbl[v >> 18];
        out += tbl[(v >> 12) & 63];
        out += tbl[(v >> 6) & 63];
        out += tbl[v & 63];
    }
    if (i < text.size()) {
        unsigned v = static_cast<unsigned char>(text[i]) << 16;
        if (i + 1 < text.size()) v |= static_cast<unsigned char>(text[i + 1]) << 8;
        out += tbl[v >> 18];
        out += tbl[(v >> 12) & 63];
        out += i + 1 < text.size() ? tbl[(v >> 6) & 63] : '=';
        out += '=';
    }
    out += "\x1b\\";
    return out;
}

/// Copy: to the terminal's clipboard (OSC 52, which reaches your own
/// machine even over ssh), and to this machine's (pbcopy on a Mac: Terminal
/// ignores OSC 52, iTerm2 too unless allowed). A middle click pastes it.
/// More than a clipboard takes (the copier this machine runs stops there, and
/// a terminal drops an OSC 52 that long): said, and false -- not a "copied"
/// that wasn't.
bool copy(Model& m, std::string text, Fx& fx) {
    if (text.size() > kCopyMax) {
        toast(m, "too much to copy (" + std::to_string(text.size() >> 20) + " MB)", fx);
        return false;
    }
    fx.out += osc52(text);
    m.clip = text;
    m.clip_here = true;
    fx.cmds.emplace_back(Clipboard{std::move(text), copy_argv(false)});
    return true;
}

/// Pictures in a split tab's frames are drawn over text: a panel or the
/// history over the frames takes them off, and the server paints them back
/// (Redraw) once the frames are showing again.
void hide_pictures(Model& m, Fx& fx) {
    if (!m.pixels.kitty || !m.split || m.pics_hidden) return;
    m.pics_hidden = true;
    fx.out += "\x1b_Ga=d,d=a,q=2\x1b\\";
}

void show_pictures(Model& m, Fx& fx) {
    if (!m.pics_hidden || m.open || m.history) return;
    m.pics_hidden = false;
    fx.send(proto::Redraw{});
}

void open_panel(Model& m, Fx& fx, PanelMode mode) {
    m.keys_direct = !m.open && (mode == PanelMode::keys || mode == PanelMode::settings);
    if (mode == PanelMode::keys) m.scroll = 0;  // (the keys page from its top)
    if (!m.open) {
        m.open = true;
        m.selected = current_item(m);
        m.scroll = 0;
        m.panel_h = 0;
        m.hover = {};
        m.bar_hover = {};
        fx.out += unlink(m);  // (before the panel covers its row)
        fx.out += clear_selection(m);
        fx.out += m.outer.ui_begin() + m.outer.place_bar() + m.outer.ui_end();  // settle the bar first
        fx.out += m.outer.set_capture(true);
        if (m.outer.screen().paste_events()) fx.out += "\x1b[?5522l";  // (a paste into the menu is text, not a program's news of one)
        hide_pictures(m, fx);
        end_scroll(m, fx, true);       // one thing over the program's rows at a time
        fx.send(proto::Watch{true});  // live screen previews while the panel is open
        m.watch_sent = 0;  // (draw_panel names the window it looks at)
        fx.send(proto::List{});
    }
    m.mode = mode;
    settle_input(m, fx);
    draw(m, fx);
}

/// Where the bar sits: on the last row while something takes the whole
/// window (fullscreen mode, panes, the history), else inline.
void repin(Model& m) {
    m.outer.set_pinned(m.history || m.settings.fullscreen() || m.split || m.settings.pinned() || (m.open && m.panel_pinned));
}

void close_panel(Model& m, Fx& fx) {
    if (!m.open) return;
    m.open = false;
    m.mode = PanelMode::list;
    m.rename_direct = false;
    m.search_direct = false;
    m.input.clear();
    m.target = -1;
    m.hover = {};
    fx.out += m.outer.ui_begin();
    if (m.panel_h > 0) fx.out += m.outer.restore_rows(m.panel_top, m.panel_top + m.panel_h - 1);
    fx.out += m.outer.ui_end();
    if (m.outer.screen().paste_events()) fx.out += "\x1b[?5522h";
    m.panel_h = 0;
    m.panel_cv = {};
    m.panel_pinned = false;  // (the bar back where it floats)
    repin(m);
    fx.send(proto::Watch{false});
    for (auto& w : m.windows.list)  // the previews are stale now: drop them
        for (auto& t : w.tabs) t.screen = {};
    if (!m.settings.mouse()) fx.out += reset_pointer(m) + m.outer.set_capture(false);  // the terminal keeps the mouse
    // What the program wrote meanwhile, now that its rows are uncovered
    // (unless the history view still covers them: it delivers it).
    if (held_any(m) && !m.history) release_held(m, fx);
    show_pictures(m, fx);
    draw_bar(m, fx);
}

void begin_input(Model& m, PanelMode mode, int target, std::string initial, Fx& fx) {
    m.mode = mode;
    if (target >= 0) note_target(m, target);
    else m.target = -1;
    m.input = std::move(initial);
    draw(m, fx);
}

/// Show the i-th tab of this window.
void select_tab(Model& m, int i, Fx& fx) {
    const auto* t = tab_at(m, i);
    if (!t) return;
    close_panel(m, fx);
    if (t->id != m.tab) fx.send(proto::SelectTab{t->id});
}

/// Open a panel row: a tab (of any window) or a window.
void open_item(Model& m, int item, Fx& fx) {
    const auto r = resolve(m, item);
    if (!r.window) return;
    close_panel(m, fx);
    if (r.window->id != m.window) fx.send(proto::Open{r.window->name});
    if (r.tab && r.tab->id != m.tab) fx.send(proto::SelectTab{r.tab->id});
    if (r.frame >= 0) fx.send(proto::FocusFrame{0, static_cast<std::uint8_t>(r.frame + 1)});  // a frame: that tab, keys to it
}

/// Row `item` by what it is (a tab, a frame of it, a window): its place in
/// the list changes as listings come.
RowId row_id(const Model& m, int item) {
    const auto r = resolve(m, item);
    if (r.tab) return {r.tab->id, r.frame, 0};
    return {0, -1, r.window ? r.window->id : 0};
}

/// Where that row is now (-1: gone).
int item_of(const Model& m, const RowId& id) {
    if (!id.tab && !id.window) return -1;
    const auto its = items(m);
    for (int i = 0; i < static_cast<int>(its.size()); ++i) {
        const auto& it = its[static_cast<std::size_t>(i)];
        const auto& w = m.windows.list[static_cast<std::size_t>(it.window)];
        const RowId here = it.tab >= 0 ? RowId{w.tabs[static_cast<std::size_t>(it.tab)].id, it.frame, 0} : RowId{0, -1, w.id};
        if (here == id) return i;
    }
    return -1;
}

/// Remember what row `item` is, so the confirm or rename that follows acts
/// on it even if rows move meanwhile.
void note_target(Model& m, int item) {
    m.target = item;
    const RowId id = row_id(m, item);
    m.target_tab = id.tab;
    m.target_frame = id.frame;
    m.target_window = id.window;
}

int target_item(const Model& m) { return item_of(m, {m.target_tab, m.target_frame, m.target_window}); }

/// A new listing: the row you're on and the one a question or a rename is
/// about are where they are now (`was`: the row you were on, before it).
void follow_rows(Model& m, const RowId& was, bool on_new, Fx& fx) {
    if (!m.open || m.mode == PanelMode::keys || m.mode == PanelMode::settings || m.mode == PanelMode::search) return;
    if (on_new) m.selected = item_count(m);
    else if (const int at = item_of(m, was); at >= 0) m.selected = at;
    if (m.target < 0) return;
    m.target = target_item(m);
    if (m.target >= 0) return;
    if (std::exchange(m.rename_direct, false)) return close_panel(m, fx);
    m.mode = PanelMode::list;  // it's gone: nothing to ask about
}

/// Close a panel row's tab or window (after the confirm).
void close_item(Model& m, int item, Fx& fx) {
    const auto r = resolve(m, item);
    m.mode = PanelMode::list;
    m.target = -1;
    if (!r.window) return;
    if (r.tab && r.frame >= 0) {  // ✕ on a frame: that frame, and its shell, go
        fx.send(proto::CloseFrame{r.tab->id, static_cast<std::uint8_t>(r.frame + 1)});
        toast(m, "closed the frame", fx);
        return draw(m, fx);
    }
    if (r.tab) {
        fx.send(proto::Close{r.tab->id, {}});
        toast(m, "closed tab " + r.tab->label, fx);
    } else {
        const std::string what = r.window->name;
        if (r.window->id == m.window) close_panel(m, fx);
        fx.send(proto::Close{0, what});
        toast(m, "closed window " + what, fx);
    }
    fx.send(proto::List{});
}

/// A tab with nothing going on closes at once (as in a browser); one
/// running something asks first.
bool tab_is_busy(const proto::TabInfo& t) {
    return t.running || t.alt_screen || !is_shell_name(t.program);
}

/// Act on a clicked (or Enter-ed) target.
void activate(Model& m, ui::Target t, Fx& fx) {
    switch (t.hit) {
        case Hit::action:
            m.armed = false;
            run_action(m, static_cast<keys::Action>(t.index), fx);
            if (!m.open) draw_bar(m, fx);
            break;
        case Hit::logo:
            m.armed = false;
            if (m.open) close_panel(m, fx);
            else open_panel(m, fx);
            break;
        case Hit::fit:  // the tab takes this terminal's size
            fx.send(proto::Typed{});
            break;
        case Hit::tab: select_tab(m, t.index, fx); break;
        case Hit::row:
            open_item(m, t.index, fx);
            break;
        case Hit::add:
        case Hit::btn_new:  // a new tab, right away (no questions: name it later if you like)
            close_panel(m, fx);
            fx.send(new_tab(m));
            break;
        case Hit::btn_window:
            if (!m.open) open_panel(m, fx);
            m.selected = item_count(m);
            begin_input(m, PanelMode::input_new, -1, "", fx);
            break;
        case Hit::new_row: begin_input(m, PanelMode::input_new, -1, "", fx); break;
        case Hit::row_rename: {
            const auto r = resolve(m, t.index);
            if (r.frame >= 0) break;  // (frames: no names of their own here)
            if (r.tab) begin_input(m, PanelMode::input_rename, t.index, r.tab->name, fx);
            else if (r.window) begin_input(m, PanelMode::input_rename, t.index, r.window->name, fx);
            break;
        }
        case Hit::btn_rename: {  // this tab
            const bool direct = !m.open;
            if (direct) open_panel(m, fx);
            const int it = current_item(m);
            const auto r = resolve(m, it);
            m.selected = it;
            begin_input(m, PanelMode::input_rename, it, r.tab ? r.tab->name : std::string{}, fx);
            m.rename_direct = direct;  // (⌃A ,: done or esc, and you're back where you were)
            break;
        }
        case Hit::tab_close: {  // the ✕ on a bar tab
            const auto* tab = tab_at(m, t.index);
            if (!tab) break;
            const auto policy = m.settings.confirm();
            if (policy == "never" || (policy == "busy" && !tab->any_busy && !(tab->panes <= 1 && tab_is_busy(*tab)))) {
                fx.send(proto::Close{tab->id, {}});
                fx.send(proto::List{});
                m.bar_hover = {};
                break;
            }
            if (!m.open) {
                // closed from the bar (its ✕, a middle click, ⌃A x): the bar
                // asks, right where you are. The menu asks only for closes
                // made in the menu.
                m.armed = false;
                m.confirm_tab = tab->id;
                m.confirm_frame = false;
                m.bar_hover = {};
                draw_bar(m, fx);
                break;
            }
            m.mode = PanelMode::confirm_close;
            m.selected = item_of_tab(m, t.index);
            note_target(m, m.selected);
            draw(m, fx);
            break;
        }
        case Hit::bar_close_yes:
            if (const auto* tab = confirming(m)) {
                if (m.confirm_frame) fx.send(proto::CloseFrame{});
                else fx.send(proto::Close{tab->id, {}});
                fx.send(proto::List{});
            }
            m.confirm_tab = 0;
            m.confirm_frame = false;
            m.bar_hover = {};
            draw_bar(m, fx);
            break;
        case Hit::bar_close_no:
            m.confirm_tab = 0;
            m.confirm_frame = false;
            m.bar_hover = {};
            draw_bar(m, fx);
            break;
        case Hit::row_close: {
            const auto r = resolve(m, t.index);
            if (r.tab && r.frame >= 0) {  // a frame: ask only if something runs in it
                if (r.window->id != m.window) break;  // (another window's: from that window)
                const auto policy = m.settings.confirm();
                const bool ask = policy == "always" || (policy != "never" && frame_busy(*r.tab, r.frame));
                if (!ask) {
                    m.selected = t.index;
                    close_item(m, t.index, fx);
                    break;
                }
            }
            m.mode = PanelMode::confirm_close;
            note_target(m, t.index);
            m.selected = t.index;
            draw(m, fx);
            break;
        }
        case Hit::confirm_yes: {
            const int now_at = target_item(m);  // (rows may have moved since the ✕)
            if (now_at >= 0) close_item(m, now_at, fx);
            else {
                m.mode = PanelMode::list;
                m.target = -1;
                draw(m, fx);
            }
            break;
        }
        case Hit::confirm_no:
            m.mode = PanelMode::list;
            m.target = -1;
            draw(m, fx);
            break;
        case Hit::btn_detach:
            close_panel(m, fx);
            fx.send(proto::Detach{});
            break;
        case Hit::btn_keys:
            m.keys_direct = false;  // (reached from the list: esc goes back to it)
            m.mode = m.mode == PanelMode::keys ? PanelMode::list : PanelMode::keys;
            if (m.mode == PanelMode::keys) m.scroll = 0;  // (its top)
            else clamp_selection(m);
            draw(m, fx);
            break;
        case Hit::btn_settings:
            m.keys_direct = false;  // (reached from the list: esc goes back to it)
            if (!m.open) open_panel(m, fx);
            if (m.mode == PanelMode::settings) {
                m.mode = PanelMode::list;
                m.selected = current_item(m);
            } else {
                m.mode = PanelMode::settings;
                m.selected = 0;
            }
            m.scroll = 0;
            draw(m, fx);
            break;
        case Hit::setting:
            m.selected = t.index;
            draw(m, fx);
            break;
        case Hit::setting_choice:
            m.selected = t.index / ui::kChoiceStride;
            change_setting(m, static_cast<Opt>(t.index / ui::kChoiceStride), t.index % ui::kChoiceStride, fx);
            break;
        case Hit::setting_section:
            m.selected = first_of_section(t.index);
            draw(m, fx);
            break;
        case Hit::setting_reset:
            m.selected = t.index;
            change_setting(m, static_cast<Opt>(t.index), 0, fx);
            break;
        case Hit::btn_edit_config: {
            // your editor, on the file, in a new tab: save, and every zero applies it
            if (!maya::platform::path_exists(Settings::path())) m.settings.save();
            proto::NewTab nt;
            nt.command = maya::platform::editor_argv(Settings::path());
            close_panel(m, fx);
            fx.send(nt);
            break;
        }
        case Hit::btn_close: close_panel(m, fx); break;
        case Hit::search:
            if (m.mode != PanelMode::search) begin_search(m, fx);
            break;
        case Hit::found: run_found(m, t.index, fx); break;
        case Hit::card: open_item(m, t.index, fx); break;  // a tab of the window shown: go there
        case Hit::preview:
            if (t.index < 0) {  // nothing selected: a click there is done
                close_panel(m, fx);
            } else {
                open_item(m, t.index, fx);  // a click on the live screen goes there
            }
            break;
        default: break;
    }
}

// ── find anything ─────────────────────────────────────────────────────────
//
// One field for everything: windows (by name), tabs (by name, program,
// folder or title, in any window), actions ("new tab", "detach") and every
// settings choice ("accent pink", "clock on"). Each result carries the
// target a click on it would hit, so ↵ runs exactly what clicking does.

namespace {
std::string home_short(std::string p) { return paths::tilde(std::move(p)); }
}  // namespace

void refresh_found(Model& m) {
    using K = ui::Found::Kind;
    std::vector<ui::Found> out;
    const std::string& q = m.input;
    const auto its = items(m);
    int order = 0;  // empty query: keep a sensible order
    const auto best_of = [&](ui::Found f, std::initializer_list<std::string_view> also) {
        if (q.empty()) {
            f.score = -(++order);
            out.push_back(std::move(f));
            return;
        }
        int score = -1;
        std::vector<std::uint16_t> hits;
        if (auto mt = ui::fuzzy(f.title, q)) score = mt->score + 8, hits = mt->positions;  // the name counts most
        for (const auto field : also)
            if (auto mt = ui::fuzzy(field, q); mt && mt->score > score) score = mt->score, hits.clear();
        if (score < 0) return;
        f.score = score;
        f.hits = std::move(hits);
        out.push_back(std::move(f));
    };

    // tabs: this window's first, then the rest
    for (int pass = 0; pass < 2; ++pass)
        for (int i = 0; i < static_cast<int>(its.size()); ++i) {
            const auto& it = its[static_cast<std::size_t>(i)];
            const auto& w = m.windows.list[static_cast<std::size_t>(it.window)];
            if ((w.id == m.window) != (pass == 0) || !it.is_tab()) continue;
            const auto& t = w.tabs[static_cast<std::size_t>(it.tab)];
            ui::Found f;
            f.kind = K::tab;
            f.title = t.label;
            // which tab (two in one folder are told apart), what runs in it, where
            {
                std::string d = w.id == m.window ? std::string{} : w.name + " · ";
                d += t.id == m.tab && w.id == m.window ? std::string("here") : "tab " + std::to_string(it.tab + 1);
                if (t.running && !t.command.empty()) d += " · ◌ " + t.command;
                else if (t.alt_screen && !t.program.empty()) d += " · ▣ " + t.program;
                f.detail = d + " · " + home_short(t.cwd);
            }
            f.target = {Hit::row, i};
            f.item = i;
            // its folder's own name counts like a name: "web" finds every tab in ~/src/web
            const std::string_view cwd = t.cwd;
            const std::string base(cwd.substr(cwd.find_last_of('/') == cwd.npos ? 0 : cwd.find_last_of('/') + 1));
            best_of(std::move(f), {t.program, base, t.cwd, t.title, w.name});
        }
    for (int i = 0; i < static_cast<int>(its.size()); ++i) {
        const auto& it = its[static_cast<std::size_t>(i)];
        if (!it.is_window()) continue;
        const auto& w = m.windows.list[static_cast<std::size_t>(it.window)];
        ui::Found f;
        f.kind = K::window;
        f.title = w.name;
        f.detail = std::to_string(w.tabs.size()) + (w.tabs.size() == 1 ? " tab" : " tabs") +
                   (w.id == m.window ? " · this window" : w.clients ? " · open elsewhere" : " · waiting");
        f.target = {Hit::row, i};
        f.item = i;
        best_of(std::move(f), {"window"});
    }

    // actions
    int here = -1;  // this window's row, for "rename this window"
    for (int i = 0; i < static_cast<int>(its.size()); ++i)
        if (its[static_cast<std::size_t>(i)].is_window() && m.windows.list[static_cast<std::size_t>(its[static_cast<std::size_t>(i)].window)].id == m.window)
            here = i;
    const auto act = [&](std::string title, std::string detail, ui::Target t) {
        ui::Found f;
        f.kind = K::action;
        f.title = std::move(title);
        f.detail = std::move(detail);
        f.target = t;
        best_of(std::move(f), {f.detail});
    };
    using A = keys::Action;
    const auto key = [](A a) { return ui::Target{Hit::action, static_cast<int>(a)}; };
    act("New tab", "in this window", {Hit::btn_new, -1});
    act("New window", "with a tab of its own", {Hit::btn_window, -1});
    act("Next tab", "", key(A::next));
    act("Previous tab", "", key(A::previous));
    act("Last tab", "the one you were in before", key(A::last));
    act("Move this tab left", "", key(A::move_left));
    act("Move this tab right", "", key(A::move_right));
    act("Rename this tab", "", {Hit::btn_rename, -1});
    if (here >= 0) act("Rename this window", m.window_name, {Hit::row_rename, here});
    act("Close this tab", "", key(A::kill));
    act("Split right", "a new frame beside this one", key(A::split_right));
    act("Split down", "a new frame below this one", key(A::split_down));
    if (m.split) act("Zoom this frame", "fill the tab with it; again: back", key(A::zoom_frame));
    act("Detach", "leave; this window keeps running", {Hit::btn_detach, -1});
    act("Search this tab's history", "every match lit, n/N to jump", key(A::history));
    act("Keys & mouse", "what everything does", {Hit::btn_keys, -1});
    act("Settings", "colours, prefix, bar, mouse, …", {Hit::btn_settings, -1});
    act("Redraw", "repaint the screen", key(A::redraw));

    // every settings choice, once you type ("accent pink", "clock on")
    if (!q.empty()) {
        const auto& opts = options();
        for (std::size_t o = 0; o < opts.size(); ++o)
            for (std::size_t c = 0; c < opts[o].choices.size(); ++c) {
                ui::Found f;
                f.kind = K::setting;
                f.title = std::string(opts[o].label) + ": " + opts[o].choices[c].label;
                const bool now = m.settings.get(static_cast<Opt>(o)) == static_cast<int>(c);
                f.detail = now ? "✓ current" : "setting";
                f.about = opts[o].help;
                f.target = {Hit::setting_choice, static_cast<int>(o) * ui::kChoiceStride + static_cast<int>(c)};
                best_of(std::move(f), {opts[o].key, opts[o].choices[c].value});
            }
    }

    std::ranges::stable_sort(out, [](const ui::Found& a, const ui::Found& b) { return a.score > b.score; });
    // A strong match (the words you typed, together or at word starts) makes
    // the scattered ones noise: "web" finds ~/src/web, not "When Busy".
    if (!out.empty() && out.front().score > 0)
        std::erase_if(out, [best = out.front().score](const ui::Found& f) { return f.score * 2 < best; });
    if (out.size() > 60) out.resize(60);
    m.found = std::move(out);
}

void begin_search(Model& m, Fx& fx) {
    m.mode = PanelMode::search;
    m.search_direct = false;  // (from the map: esc goes back to it; ⌃A / says otherwise)
    m.input.clear();
    m.selected = m.scroll = 0;
    m.hover = {};
    draw(m, fx);
}

void end_search(Model& m, Fx& fx) {
    if (std::exchange(m.search_direct, false)) return close_panel(m, fx);  // (opened by itself: back where you were)
    m.mode = PanelMode::list;
    m.input.clear();
    m.found.clear();
    m.selected = current_item(m);
    m.hover = {};
    draw(m, fx);
}

/// ↵ or a click on result `i`: do what it is.
void run_found(Model& m, int i, Fx& fx) {
    refresh_found(m);
    if (i < 0 || i >= static_cast<int>(m.found.size())) {
        if (m.input.empty()) return;
        // nothing matched: a new window called that
        const std::string name = m.input;
        close_panel(m, fx);
        fx.send(proto::NewWindow{name, "", m.settings.shell_command()});
        return;
    }
    const ui::Found f = m.found[static_cast<std::size_t>(i)];
    // leave search first, so actions that change the panel's mode win
    m.mode = PanelMode::list;
    m.input.clear();
    m.found.clear();
    if (f.target.hit == Hit::setting_choice) m.selected = f.target.index / ui::kChoiceStride;
    activate(m, f.target, fx);
    if (m.open && f.target.hit == Hit::setting_choice) {
        m.selected = current_item(m);
        draw(m, fx);
    }
}

void commit_input(Model& m, Fx& fx) {
    std::string name = m.input;
    while (!name.empty() && name.back() == ' ') name.pop_back();
    if (m.mode == PanelMode::input_new) {  // a new window, shown here
        close_panel(m, fx);
        fx.send(proto::NewWindow{name, "", m.settings.shell_command()});
        return;
    }
    if (m.mode == PanelMode::input_rename) {
        const auto r = resolve(m, target_item(m));  // the row as it is now (rows may have moved)
        if (r.tab) {
            if (name != r.tab->name) fx.send(proto::Rename{r.tab->id, {}, name});  // empty: automatic again
        } else if (r.window && !name.empty() && name != r.window->name) {
            fx.send(proto::Rename{0, r.window->name, name});
            if (r.window->id == m.window) m.window_name = name;
        }
        fx.send(proto::List{});
        if (std::exchange(m.rename_direct, false)) return close_panel(m, fx);
        m.mode = PanelMode::list;
        m.target = -1;
        draw(m, fx);
    }
}

void edit_line(std::string& s, const Key& k) {
    if (k.special == Special::backspace) {
        while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xc0) == 0x80) s.pop_back();
        if (!s.empty()) s.pop_back();
    } else if (k.ctrl && k.cp == U'u') {
        s.clear();
    } else if (k.ctrl && k.cp == U'w') {
        while (!s.empty() && s.back() == ' ') s.pop_back();
        while (!s.empty() && s.back() != ' ') s.pop_back();
    } else if (!k.ctrl && !k.alt && k.special == Special::none && k.cp >= 0x20 && keys::typable(k.cp) && s.size() < 64) {
        toe::term::append_utf8(s, k.cp);
    }
}

void panel_key(Model& m, const Key& k, Fx& fx) {
    // Esc then the prefix, fast (one read): ESC ⌃A decodes as Alt+⌃A, which
    // means nothing here -- it's the two keys you pressed.
    if (k.alt && k.ctrl && k.cp == static_cast<char32_t>(m.prefix)) {
        panel_key(m, Key{.special = Special::escape}, fx);
        if (m.open) return panel_key(m, Key{.cp = k.cp, .ctrl = true}, fx);
        m.armed = true;
        return draw_bar(m, fx);
    }
    const bool esc = k.special == Special::escape || (k.ctrl && (k.cp == U'c' || k.cp == U'g'));
    if (k.ctrl && k.cp == static_cast<char32_t>(m.prefix)) {
        // The prefix from the menu: the menu goes, and the next key is a command
        // (⌃A o from the map opens settings) -- not a letter typed at the shell.
        close_panel(m, fx);
        m.armed = true;
        draw_bar(m, fx);
        return;
    }

    if (m.mode == PanelMode::search) {
        m.hover = {};
        const int nf = static_cast<int>(m.found.size());
        if (esc || (k.special == Special::backspace && m.input.empty())) return end_search(m, fx);
        if (k.special == Special::enter) return run_found(m, m.selected, fx);
        if (k.special == Special::up || k.special == Special::backtab || (k.ctrl && (k.cp == U'p' || k.cp == U'k'))) {
            m.selected = nf ? (m.selected + nf - 1) % nf : 0;
        } else if (k.special == Special::down || k.special == Special::tab || (k.ctrl && (k.cp == U'n' || k.cp == U'j'))) {
            m.selected = nf ? (m.selected + 1) % nf : 0;
        } else if (k.special == Special::page_up || k.special == Special::page_down) {
            const int step = std::max(1, list_rows(m, std::max(nf, 1)));
            m.selected = std::clamp(m.selected + (k.special == Special::page_up ? -step : step), 0, std::max(0, nf - 1));
        } else {
            const std::string before = m.input;
            edit_line(m.input, k);
            if (m.input != before) m.selected = m.scroll = 0;  // a new query: start from the best
        }
        return draw(m, fx);
    }

    if (m.mode == PanelMode::input_new || m.mode == PanelMode::input_rename) {
        if (esc) {
            if (std::exchange(m.rename_direct, false)) return close_panel(m, fx);
            m.mode = PanelMode::list;
            m.target = -1;
            return draw(m, fx);
        }
        if (k.special == Special::enter) return commit_input(m, fx);
        edit_line(m.input, k);
        return draw(m, fx);
    }
    if (m.mode == PanelMode::confirm_close) {
        if (k.cp == U'y' || k.special == Special::enter) return activate(m, {Hit::confirm_yes, m.target}, fx);
        return activate(m, {Hit::confirm_no, m.target}, fx);
    }
    if (esc) {
        if (m.mode == PanelMode::keys && !m.keys_direct) return activate(m, {Hit::btn_keys, -1}, fx);
        if (m.mode == PanelMode::settings && !m.keys_direct) return activate(m, {Hit::btn_settings, -1}, fx);
        return close_panel(m, fx);
    }
    if (m.mode == PanelMode::keys) {  // (the page scrolls where it doesn't fit: the view clamps it)
        if (k.special == Special::up) m.scroll = std::max(0, m.scroll - 1);
        else if (k.special == Special::down) m.scroll = std::min(m.scroll + 1, 200);
        else if (k.special == Special::page_up) m.scroll = std::max(0, m.scroll - 8);
        else if (k.special == Special::page_down) m.scroll = std::min(m.scroll + 8, 200);
        else return;
        return draw(m, fx);
    }
    if (m.mode == PanelMode::settings) {
        const int n = static_cast<int>(options().size());
        const Opt here = static_cast<Opt>(m.selected);
        m.hover = {};
        if (k.special == Special::up || k.cp == U'k') m.selected = std::max(0, m.selected - 1);
        else if (k.special == Special::down || k.cp == U'j') m.selected = std::min(n - 1, m.selected + 1);
        else if (k.special == Special::tab || k.cp == U']') m.selected = first_of_section(section_of(m.selected) + 1);  // the next section
        else if (k.special == Special::backtab || k.cp == U'[') m.selected = first_of_section(section_of(m.selected) - 1);
        else if (k.special == Special::home || k.cp == U'g') m.selected = 0;
        else if (k.special == Special::end || k.cp == U'G') m.selected = n - 1;
        else if (k.special == Special::left || k.cp == U'h')
            return change_setting(m, here, m.settings.get(here) - 1, fx);
        else if (k.cp == U'e' && !k.ctrl && !k.alt) return activate(m, {Hit::btn_edit_config, -1}, fx);
        else if ((k.special == Special::backspace || k.special == Special::del || k.cp == U'r') && m.settings.get(here) != 0)
            return change_setting(m, here, 0, fx);  // back to the default
        else if (k.special == Special::right || k.special == Special::enter || k.cp == U'l' || k.cp == U' ')
            return change_setting(m, here, m.settings.get(here) + 1, fx);
        else if (k.cp >= U'1' && k.cp <= U'9') {  // a number: that choice
            const int c = static_cast<int>(k.cp - U'1');
            if (c < static_cast<int>(options()[static_cast<std::size_t>(m.selected)].choices.size())) return change_setting(m, here, c, fx);
        }
        return draw(m, fx);
    }

    const int n = item_count(m);
    const int rows = list_rows(m, item_count(m));
    m.hover = {};
    if (k.special == Special::up || k.special == Special::backtab || (k.ctrl && (k.cp == U'p' || k.cp == U'k')) || k.cp == U'k') {
        m.selected = (m.selected + n) % (n + 1);
    } else if (k.special == Special::down || k.special == Special::tab || (k.ctrl && (k.cp == U'n' || k.cp == U'j')) || k.cp == U'j') {
        m.selected = (m.selected + 1) % (n + 1);
    } else if (k.special == Special::left) {
        close_panel(m, fx);
        return fx.send(proto::Cycle{-1});
    } else if (k.special == Special::right) {
        close_panel(m, fx);
        return fx.send(proto::Cycle{1});
    } else if (k.special == Special::page_up) {
        m.selected = std::max(0, m.selected - rows);
    } else if (k.special == Special::page_down) {
        m.selected = std::min(n, m.selected + rows);
    } else if (k.special == Special::home) {
        m.selected = 0;
    } else if (k.special == Special::end) {
        m.selected = n;
    } else if (k.special == Special::enter) {
        return activate(m, m.selected == n ? ui::Target{Hit::new_row, -1} : ui::Target{Hit::row, m.selected}, fx);
    } else if (k.cp >= U'1' && k.cp <= U'9' && !k.ctrl && !k.alt) {
        return select_tab(m, static_cast<int>(k.cp - U'1'), fx);
    } else if (k.cp == U'n' || k.cp == U'c' || k.cp == U't' || k.cp == U'+') {
        return activate(m, {Hit::btn_new, -1}, fx);
    } else if (k.cp == U'/' || k.cp == U'f') {
        return begin_search(m, fx);
    } else if (k.cp == U'o') {
        return activate(m, {Hit::btn_settings, -1}, fx);
    } else if (k.cp == U'w' || k.cp == U'N') {
        return activate(m, {Hit::btn_window, -1}, fx);
    } else if (k.cp == U'r' || k.cp == U',') {
        if (m.selected < n) return activate(m, {Hit::row_rename, m.selected}, fx);
    } else if (k.cp == U'x' || k.special == Special::del) {
        if (m.selected < n) return activate(m, {Hit::row_close, m.selected}, fx);
    } else if (k.cp == U'd') {
        return activate(m, {Hit::btn_detach, -1}, fx);
    } else if (k.cp == U'?') {
        return activate(m, {Hit::btn_keys, -1}, fx);
    } else if (k.cp == U'q') {
        return close_panel(m, fx);
    }
    draw(m, fx);
}

// ── the mouse ─────────────────────────────────────────────────────────────

std::optional<Mouse> parse_sgr_mouse(std::string_view seq) {  // "\e[<b;x;yM"
    Mouse ev;
    ev.release = seq.back() == 'm';
    std::string_view p = seq.substr(3, seq.size() - 4);
    int* f[] = {&ev.b, &ev.x, &ev.y};
    for (int k = 0; k < 3; ++k) {
        const auto semi = p.find(';');
        const auto part = p.substr(0, semi);
        if (std::from_chars(part.data(), part.data() + part.size(), *f[k]).ec != std::errc{}) return std::nullopt;
        if (semi == p.npos) {
            if (k < 2) return std::nullopt;
            break;
        }
        p.remove_prefix(semi + 1);
        if (k == 2) ev.handled = p == "1";  // passive tracking's fourth field
    }
    if (ev.x < 1 || ev.y < 1 || ev.b < 0 || ev.b > 255) return std::nullopt;  // not a place on the screen
    return ev;
}

/// The classic encoding: ESC [ M, then button, column, row, each + 32. Its
/// release doesn't say which button (3): `down`, the one that went down.
std::optional<Mouse> classic_mouse(std::string_view seq, int& down) {
    if (seq.size() != 6) return std::nullopt;
    Mouse ev;
    ev.b = static_cast<unsigned char>(seq[3]) - 32;
    ev.x = static_cast<unsigned char>(seq[4]) - 32;
    ev.y = static_cast<unsigned char>(seq[5]) - 32;
    if (ev.b < 0 || ev.x < 1 || ev.y < 1) return std::nullopt;
    const bool motion = ev.b & 32, wheel = ev.b & 64;
    if (!motion && !wheel && (ev.b & 3) == 3) {  // a release: of the button that was down
        ev.release = true;
        ev.b = (ev.b & ~3) | (down & 3);
        down = -1;
    } else if (!motion && !wheel) {
        down = ev.b & 3;
    }
    return ev;
}

ui::Target hit_at(const Model& m, int x1, int y1) {
    const int x = x1 - 1, y = y1 - 1;
    if (y == m.outer.bar_row()) return m.bar_cv.hit(x, 0);
    if (m.open && y >= m.panel_top && y < m.panel_top + m.panel_h) return m.panel_cv.hit(x, y - m.panel_top);
    return {};
}

void panel_mouse(Model& m, const Mouse& ev, Fx& fx) {
    const int y = ev.y - 1;
    const bool in_panel = y >= m.panel_top && y < m.panel_top + m.panel_h;
    const bool on_bar = y == m.outer.bar_row();
    const ui::Target t = hit_at(m, ev.x, ev.y);
    if (ev.wheel()) {
        if (in_panel && m.mode == PanelMode::keys) {  // (the keys page, where it doesn't fit)
            m.scroll = std::clamp(m.scroll + ((ev.b & 1) ? 2 : -2), 0, 200);
            return draw(m, fx);
        }
        if (in_panel && m.mode == PanelMode::settings) {
            const int step = (ev.b & 1) ? 1 : -1;
            if (t.hit == Hit::setting_section && t.index >= 0)
                m.selected = first_of_section(t.index + step);
            else
                m.selected += step;
            m.hover = {};
            clamp_selection(m);
            draw(m, fx);
            return;
        }
        if (in_panel && m.mode == PanelMode::search) {
            const int nf = static_cast<int>(m.found.size());
            m.selected = std::clamp(m.selected + ((ev.b & 1) ? 1 : -1), 0, std::max(0, nf - 1));
            m.hover = {};
            draw(m, fx);
        }
        if (in_panel && m.mode == PanelMode::list) {
            const int n = item_count(m);
            m.selected = std::clamp(m.selected + ((ev.b & 1) ? 1 : -1), 0, n);
            m.hover = {};
            draw(m, fx);
        }
        return;
    }
    if (ev.motion()) {
        if (!(t == m.hover)) {
            m.hover = t;
            draw(m, fx);
        }
        return;
    }
    if (ev.release || ev.button() != 0) return;  // act on a left press
    if (!in_panel && !on_bar) return close_panel(m, fx);  // a click on the program: done here
    if (t.hit == Hit::none || t.hit == Hit::list) return;
    if (t.hit == Hit::row) m.selected = t.index;  // one click opens: no double-click to learn
    activate(m, t, fx);
}

/// Split panel input into mouse events and key bytes, in order.
/// An SGR mouse report at s[0] ("ESC [ < b ; x ; y M"): its length; 0 when
/// it isn't finished yet; npos when it can't be one (garbage, not to be
/// mistaken for -- or to swallow -- typed text).
std::size_t sgr_report_len(std::string_view s) {
    std::size_t j = 3;
    while (j < s.size() && ((s[j] >= '0' && s[j] <= '9') || s[j] == ';')) ++j;
    if (j == s.size()) return j < 32 ? 0 : std::string_view::npos;
    return s[j] == 'M' || s[j] == 'm' ? j + 1 : std::string_view::npos;
}

/// Pasted text, in the menu: it goes into the line being typed (a search, a
/// name) as text -- its control characters dropped -- and nowhere else. What's
/// left of a character cut in two by the read is returned.
static std::string panel_paste(Model& m, std::string_view text, Fx& fx) {
    if (m.mode != PanelMode::search && m.mode != PanelMode::input_new && m.mode != PanelMode::input_rename) return {};
    std::string plain;
    for (const char ch : text)
        if (static_cast<unsigned char>(ch) >= 0x20 && ch != 0x7f) plain += ch;
    std::string rest;
    for (const Key& k : keys::decode(plain, rest, false)) {
        if (m.input.size() >= 64 || !m.open) break;  // (edit_line's limit: no more fits)
        if (!k.ctrl && !k.alt && k.special == Special::none) panel_key(m, k, fx);
    }
    return rest.size() < 4 ? rest : std::string{};
}

void panel_input(Model& m, std::string_view in, Fx& fx) {
    static constexpr std::string_view paste_on = "\x1b[200~", paste_off = "\x1b[201~";
    std::string buf = std::exchange(m.key_rest, {});
    buf.append(in);
    std::string_view s = buf;
    std::size_t i = 0;
    while (i < s.size()) {
        // A paste (bracketed: every terminal zero asks) is text, never the
        // menu's keys -- pasted "x" would close a tab, "y" say yes to it.
        if (m.in_paste) {
            const auto e = s.find(paste_off, i);
            std::string_view text = s.substr(i, e == s.npos ? s.npos : e - i);
            std::string_view half;  // the end marker, cut in two by the read
            if (e == s.npos)
                for (std::size_t n = std::min(text.size(), paste_off.size() - 1); n > 0; --n)
                    if (paste_off.starts_with(text.substr(text.size() - n))) {
                        half = text.substr(text.size() - n);
                        text.remove_suffix(n);
                        break;
                    }
            std::string cut = panel_paste(m, text, fx);
            if (e == s.npos) {
                m.key_rest = half.empty() ? std::move(cut) : std::string(half);
                return;
            }
            m.in_paste = false;
            i = e + paste_off.size();
            continue;
        }
        auto ms = s.find("\x1b[<", i);
        const auto cs = s.find("\x1b[M", i);  // the classic encoding (no SGR here)
        bool classic = cs != s.npos && cs < ms;
        if (classic) ms = cs;
        const auto ps = s.find(paste_on, i);
        const bool paste = ps != s.npos && ps < ms;
        if (paste) {
            ms = ps;
            classic = false;
        }
        const std::string_view keys_part = s.substr(i, ms == s.npos ? s.npos : ms - i);
        if (!keys_part.empty()) {
            std::string rest;
            // (a mouse report follows: what's before it is complete -- a lone
            // ESC there is the Esc key, not the start of something)
            std::size_t taken = 0;  // bytes of keys_part the keys so far used
            const auto step = [&] {  // past the next whole key
                for (std::size_t len = 1; taken + len <= keys_part.size(); ++len) {
                    std::string r2;
                    if (keys::decode(keys_part.substr(taken, len), r2, false).size() == 1 && r2.empty()) {
                        taken += len;
                        return;
                    }
                }
            };
            const auto keys = keys::decode(keys_part, rest, ms != s.npos);
            for (std::size_t n = 0; n < keys.size(); ++n) {
                panel_key(m, keys[n], fx);
                step();
                if (!m.open) {
                    // The menu closed on this key (⌃A: the next key is a
                    // command; ↵ opened something): what came after it in the
                    // same read is live input -- ⌃A o pressed fast is one read.
                    if (const std::size_t at = i + taken; at < s.size()) live_input(m, s.substr(at), fx);
                    return;
                }
            }
            if (!rest.empty() && ms == s.npos) {
                m.key_rest = rest;
                return;
            }
        }
        if (ms == s.npos) break;
        if (paste) {
            m.in_paste = true;
            i = ms + paste_on.size();
            continue;
        }
        if (classic) {
            if (s.size() - ms < 6) {
                m.key_rest.assign(s.substr(ms));
                return;
            }
            if (auto ev = classic_mouse(s.substr(ms, 6), m.classic_down)) panel_mouse(m, *ev, fx);
            i = ms + 6;
            if (!m.open) return live_input(m, s.substr(i), fx);
            continue;
        }
        const std::size_t len = sgr_report_len(s.substr(ms));
        if (len == 0) {
            m.key_rest.assign(s.substr(ms));
            return;
        }
        if (len == std::string_view::npos) {  // not a report: skip its start
            i = ms + 3;
            continue;
        }
        const std::size_t end = ms + len - 1;
        if (auto ev = parse_sgr_mouse(s.substr(ms, end - ms + 1))) panel_mouse(m, *ev, fx);
        i = end + 1;
        if (!m.open) {
            // The panel closed (a click switched tabs, say): what's left
            // of this read is live input again -- minus mouse stragglers.
            live_input(m, s.substr(i), fx);
            return;
        }
    }
}

}  // namespace zero::client::detail
