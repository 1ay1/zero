// The client's pure logic: windows and tabs, settings, drawing the bar and the panel.

#include "program_detail.hpp"

namespace zero::client::detail {

// ── windows and tabs ────────────────────────────────────────────────────────

/// This terminal's window, as the server last described it.
const proto::WindowInfo* my_window(const Model& m) {
    for (const auto& w : m.windows.list)
        if (w.id == m.window) return &w;
    return nullptr;
}

/// Each tab called what the bar calls it (the tab_pill setting: its folder,
/// by default), so the map, find and every question name it the same way.
void relabel(Model& m) {
    for (auto& w : m.windows.list) {
        auto labels = ui::tab_labels(w, m.settings.tab_pill());
        for (std::size_t i = 0; i < w.tabs.size() && i < labels.size(); ++i)
            if (!labels[i].empty()) w.tabs[i].label = std::move(labels[i]);
    }
}

/// The tab this terminal shows, as the server last described it.
const proto::TabInfo* current_tab(const Model& m) {
    const auto* w = my_window(m);
    if (!w) return nullptr;
    for (const auto& t : w->tabs)
        if (t.id == m.tab) return &t;
    return nullptr;
}

int tab_count(const Model& m) {
    const auto* w = my_window(m);
    return w ? static_cast<int>(w->tabs.size()) : 0;
}

/// The i-th tab of this window.
const proto::TabInfo* tab_at(const Model& m, int i) {
    const auto* w = my_window(m);
    if (!w || i < 0 || i >= static_cast<int>(w->tabs.size())) return nullptr;
    return &w->tabs[static_cast<std::size_t>(i)];
}

/// The tab the bar is asking to close, while it still exists.
const proto::TabInfo* confirming(const Model& m) {
    if (!m.confirm_tab || m.open) return nullptr;
    if (const auto* w = my_window(m))
        for (const auto& t : w->tabs)
            if (t.id == m.confirm_tab) return &t;
    return nullptr;
}

/// The panel's rows: each window, its tabs under it.
std::vector<ui::Item> items(const Model& m) {
    return ui::panel_items(m.windows);
}
int item_count(const Model& m) { return static_cast<int>(items(m).size()); }

/// The panel row of this terminal's tab.
int current_item(const Model& m) {
    const auto its = items(m);
    for (int i = 0; i < static_cast<int>(its.size()); ++i) {
        const auto& w = m.windows.list[static_cast<std::size_t>(its[static_cast<std::size_t>(i)].window)];
        const int t = its[static_cast<std::size_t>(i)].tab;
        if (w.id == m.window && t >= 0 && w.tabs[static_cast<std::size_t>(t)].id == m.tab) return i;
    }
    return 0;
}

/// The panel row of the i-th tab of this window.
int item_of_tab(const Model& m, int i) {
    const auto* tab = tab_at(m, i);
    const auto its = items(m);
    for (int k = 0; k < static_cast<int>(its.size()); ++k) {
        const auto& w = m.windows.list[static_cast<std::size_t>(its[static_cast<std::size_t>(k)].window)];
        const int t = its[static_cast<std::size_t>(k)].tab;
        if (tab && t >= 0 && w.tabs[static_cast<std::size_t>(t)].id == tab->id) return k;
    }
    return -1;
}

Resolved resolve(const Model& m, int item) {
    const auto its = items(m);
    if (item < 0 || item >= static_cast<int>(its.size())) return {};
    const auto& it = its[static_cast<std::size_t>(item)];
    const auto* w = &m.windows.list[static_cast<std::size_t>(it.window)];
    Resolved r{w, it.tab >= 0 ? &w->tabs[static_cast<std::size_t>(it.tab)] : nullptr};
    r.frame = it.frame;
    return r;
}

/// Is frame `f` (0-based) of that tab running something (closing it asks)?
bool frame_busy(const proto::TabInfo& t, int f) {
    return f >= 0 && f < static_cast<int>(t.frame_running.size()) && t.frame_running[static_cast<std::size_t>(f)];
}

std::string osc_notify(const Model& m, std::string_view title, std::string_view body) {
    std::string t = text::plain(title), b = text::plain(body);
    if (m.notify_style == "777") std::ranges::replace(t, ';', ',');  // (a field separator there)
    if (m.notify_style == "99") return "\x1b]99;i=zero:d=0;" + t + "\x1b\\\x1b]99;i=zero:d=1:p=body;" + b + "\x1b\\";
    if (m.notify_style == "777") return "\x1b]777;notify;" + t + ";" + b + "\x1b\\";
    return "\x1b]9;" + t + ": " + b + "\x1b\\";
}

// ── drawing ─────────────────────────────────────────────────────────────────

/// The ⚙ page's rows, from the settings table.
std::vector<ui::SettingRow> setting_rows(const Model& m) {
    std::vector<ui::SettingRow> out;
    const auto& opts = options();
    for (std::size_t o = 0; o < opts.size(); ++o) {
        ui::SettingRow r;
        for (std::size_t s = 0; s < sections().size(); ++s)
            if (std::string_view(sections()[s].key) == opts[o].section) r.section = sections()[s].title, r.sec = static_cast<int>(s);
        r.label = opts[o].label;
        r.help = opts[o].help;
        for (const auto& c : opts[o].choices) r.choices.emplace_back(c.label);
        r.picked = m.settings.get(static_cast<Opt>(o));
        if (static_cast<Opt>(o) == Opt::accent) {
            Settings probe;
            for (std::size_t c = 0; c < opts[o].choices.size(); ++c) {
                probe.set(Opt::accent, static_cast<int>(c));
                r.swatches.push_back(probe.accent());
            }
        }
        if (static_cast<Opt>(o) == Opt::prefix && m.prefix_forced) r.help += "  (overridden by --prefix / ZERO_PREFIX)";
        out.push_back(std::move(r));
    }
    return out;
}

/// The page's sections, each with how many of its settings you've changed.
std::vector<ui::SettingSection> setting_sections(const Model& m) {
    std::vector<ui::SettingSection> out;
    for (const auto& s : sections()) out.push_back({s.key, s.title, s.short_title, s.icon, s.about, 0});
    const auto& opts = options();
    for (std::size_t o = 0; o < opts.size(); ++o)
        if (m.settings.get(static_cast<Opt>(o)) != 0)
            for (auto& s : out)
                if (s.key == opts[o].section) ++s.changed;
    return out;
}

/// The first setting of section `s` (for a click on it in the sidebar, or ⇥).
int first_of_section(int s) {
    const auto& opts = options();
    const auto& secs = sections();
    s = (s % static_cast<int>(secs.size()) + static_cast<int>(secs.size())) % static_cast<int>(secs.size());
    for (std::size_t o = 0; o < opts.size(); ++o)
        if (std::string_view(opts[o].section) == secs[static_cast<std::size_t>(s)].key) return static_cast<int>(o);
    return 0;
}

int section_of(int o) {
    const auto& secs = sections();
    for (std::size_t s = 0; s < secs.size(); ++s)
        if (std::string_view(secs[s].key) == options()[static_cast<std::size_t>(o)].section) return static_cast<int>(s);
    return 0;
}

proto::NewTab new_tab(const Model& m) {
    proto::NewTab nt;
    nt.command = m.settings.shell_command();
    if (m.settings.new_tab_home()) nt.cwd = paths::home();
    return nt;
}

/// Input state that belongs to what was on screen: when that changes (the
/// panel opens, another tab, a resize, leaving), a held prefix goes on to
/// where it was meant for, and half-done gestures are dropped.
void settle_input(Model& m, Fx& fx) {
    if (m.nested_held) fx.send(proto::Input{*std::exchange(m.nested_held, std::nullopt)});
    m.armed = false;
    m.confirm_tab = 0;  // (a question on the bar: whatever came instead answers it "keep")
    if (m.tab_drag_active) fx.out += reset_pointer(m);
    m.tab_drag = m.tab_drop = -1;
    m.tab_drag_active = false;
    m.tab_press_x = m.tab_press_y = -1;
    m.program_drag = false;
    m.selecting = false;
}

/// Inline or fullscreen, by the one rule (proto::shows_fullscreen): the
/// Mode setting, or fullscreen while the tab shown is split. Switches the
/// terminal over now. The server decides the same from the same facts and
/// sends the tab painted for the new mode right after (it's what told us the
/// shape, or what we tell the setting) -- nothing to ask for here.
void ensure_mode(Model& m, Fx& fx) {
    const bool want = proto::shows_fullscreen(m.settings.fullscreen(), m.split);
    m.outer.set_pinned(want || m.settings.pinned());
    if (m.outer.fullscreen() == want) return;
    close_scroll(m, fx);
    fx.out += m.outer.set_fullscreen(want);
    draw_bar(m, fx);
}

/// A tab of the menu has a command running whose timer it shows.
bool menu_timing(const Model& m) {
    for (const auto& w : m.windows.list)
        for (const auto& t : w.tabs)
            if (t.running && t.started_ms > 0) return true;
    return false;
}

/// Wake on the next second, to count it.
void schedule_menu_tick(const Model& m, Fx& fx) {
    if (!m.open || !menu_timing(m)) return;
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
    fx.cmds.push_back(Cmd::after("menu-tick", std::chrono::milliseconds(1000 - ms % 1000 + 5), Pulse{0, true}));
}

/// zero's look as the server needs it (the tab-switch divider): zero's
/// palette, with the accent setting in it.
proto::Look look(const Model& m) {
    if (ui::colors_256()) return {};  // (24-bit only: the divider takes the terminal's own colours)
    const ui::Palette p = ui::zero_palette();
    const auto a = ui::accent_in(p, m.settings.value(Opt::accent));
    return {a.a, a.b, p.crust, p.surface1, p.overlay1};
}

void release_held(Model& m, Fx& fx) {
    if (std::exchange(m.held_lost, false)) {  // (more came than was held: the screen is drawn whole again)
        m.held_output.clear();
        fx.send(proto::Redraw{});
        return;
    }
    if (m.held_output.empty()) return;
    fx.out += m.outer.program(m.held_output);
    m.held_output.clear();
}

void send_pixels(Model& m, Fx& fx) {
    const sys::PixelSize px = sys::tty_cell_px(1);
    const proto::Pixels now{px.w, px.h, m.kitty && px.w > 0 && px.h > 0};
    if (now.cell_w == m.pixels.cell_w && now.cell_h == m.pixels.cell_h && now.kitty == m.pixels.kitty) return;
    m.pixels = now;
    fx.send(now);
}

/// Apply what setting `o` now says: the parts of zero that follow it change now.
void apply_setting(Model& m, Opt o, Fx& fx) {
    switch (o) {
        case Opt::tab_pill: relabel(m); break;
        case Opt::prefix:
            if (!m.prefix_forced) m.prefix = m.settings.prefix();
            break;
        case Opt::bar: repin(m); break;
        case Opt::mode: {
            // switch now: the panel off, the terminal over, the bar redrawn
            const bool was_open = m.open, direct = m.keys_direct;
            const auto mode = m.mode;
            const int selected = m.selected, scroll = m.scroll;  // (reopening picks the window's row: keep the setting's)
            close_panel(m, fx);
            ensure_mode(m, fx);
            fx.send(proto::SetMode{m.settings.fullscreen(), m.settings.live_view()});  // (the server repaints the tab for it)
            // ...but that repaint waits behind the panel, and the screen just
            // switched (fullscreen: a blank one). The tab as the mirror has it,
            // now -- one tab, one shape in both modes, so it's the same picture
            // (a split shows fullscreen either way: no switch, nothing to paint).
            if (!m.split) fx.out += m.outer.ui_begin() + m.outer.restore_rows(0, m.outer.program_size().rows - 1) + m.outer.ui_end();
            if (was_open) {
                open_panel(m, fx, mode == PanelMode::settings ? PanelMode::settings : PanelMode::list);
                m.keys_direct = direct;  // (esc goes back where it came from: the map, or out)
                if (mode == PanelMode::settings) {
                    m.selected = selected, m.scroll = scroll;
                    draw(m, fx);
                }
            }
            break;
        }
        case Opt::accent: fx.send(look(m)); break;
        case Opt::live_view: fx.send(proto::SetMode{m.settings.fullscreen(), m.settings.live_view()}); break;
        case Opt::mouse:
        case Opt::wheel:
            m.lent = false;
            sync_mouse(m, fx);
            break;
        default: break;
    }
}

/// Was zero.vibe saved (from an editor, another zero)? Read it, apply what
/// changed, say what. A file that doesn't parse keeps the settings as they
/// were and says where it broke; on the settings page too.
void read_config(Model& m, Fx& fx) {
    const std::uint64_t now = config_stamp();
    if (now == m.config_stamp) return;
    m.config_stamp = now;
    const auto text = sys::read_file(Settings::path());
    if (!text) return;  // gone: keep what we have (the next change writes it again)
    Settings::Report rep;
    const Settings next = Settings::parse(*text, Settings{}, &rep);
    m.config_problem = rep.problems.empty() ? std::string{} : rep.problems.front() + (rep.problems.size() > 1 ? " (+" + std::to_string(rep.problems.size() - 1) + " more)" : "");
    if (!rep.ok) {
        toast(m, "zero.vibe kept as it was: " + rep.problems.front(), fx);
        if (m.open) draw(m, fx);
        return;
    }
    int changed = 0;
    std::string what;
    const Settings before = m.settings;
    m.settings = next;
    for (int o = 0; o < static_cast<int>(Opt::count); ++o)
        if (before.get(static_cast<Opt>(o)) != next.get(static_cast<Opt>(o))) {
            ++changed;
            what = options()[static_cast<std::size_t>(o)].label;
            apply_setting(m, static_cast<Opt>(o), fx);
        }
    if (changed) toast(m, "zero.vibe: " + (changed == 1 ? what : std::to_string(changed) + " settings") + " applied", fx);
    else if (!m.config_problem.empty()) toast(m, "zero.vibe: " + m.config_problem, fx);
    draw(m, fx);
}

/// Pick choice `i` of setting `o`: apply it now, save it, say so.
void change_setting(Model& m, Opt o, int i, Fx& fx) {
    read_config(m, fx);  // (saved elsewhere since the last look: the whole file is written below, theirs included)
    m.settings.set(o, i);
    apply_setting(m, o, fx);
    const bool saved = m.settings.save();
    m.config_stamp = config_stamp();  // (our own write: not a change to read back)
    m.config_problem.clear();
    const auto& opt = options()[static_cast<std::size_t>(o)];
    toast(m, std::string(opt.label) + ": " + opt.choices[static_cast<std::size_t>(m.settings.get(o))].label +
                 (saved ? " · saved" : " · couldn't save"),
          fx);
    draw(m, fx);
}

/// Focus takes a shared tab's size only once it stays this long (alt-tabbing
/// past a terminal doesn't reflow the tab in every one); a key takes it at once.

void draw_bar(Model& m, Fx& fx, bool relayout, bool redraw) {
    if (m.resize_wait.queries > 0) return;  // (a resize is being measured: after the answer)
    repin(m);  // wherever it belongs now (history shown, ...)
    sync_mouse(m, fx);
    ui::BarView v;
    proto::WindowInfo fallback;  // before the first listing: just the name
    fallback.name = m.window_name;
    v.window = my_window(m) ? my_window(m) : &fallback;
    v.current_tab = m.tab;
    v.tab_pill = m.settings.tab_pill();
    v.active = m.open;
    v.hover = m.open ? m.hover : m.bar_hover;
    v.seen = &m.seen;
    v.heard = &m.heard;
    v.now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    v.prefix = m.prefix;
    v.toast = m.toast;
    v.lent = m.lent && !m.outer.captured();
    v.accent = m.settings.accent();
    v.accent2 = m.settings.accent2();
    v.armed = m.armed && !m.open;
    v.confirm = confirming(m);
    if (!v.confirm) m.confirm_tab = 0;  // (it ended by itself meanwhile: nothing to ask)
    if (v.confirm) v.armed = false;
    v.confirm_frame = m.confirm_frame;
    v.nested = current_tab(m) && current_tab(m)->nested;
    v.split_only_hidden = !m.split;
    if (m.picking_frame)
        if (const auto* t = current_tab(m)) v.picking = t->panes;
    v.drag_from = m.tab_drag_active ? m.tab_drag : -1;
    v.drag_to = m.tab_drag_active ? m.tab_drop : -1;
    if (!m.sizing.here && m.sizing.tab == m.tab && m.tab != 0) {
        v.other_sized = true;
        v.other_size = m.sizing.size;
    }
    v.others = m.sizing.tab == m.tab ? m.sizing.others : 0;
    if (m.window != 0 && m.window != m.word_win) {  // arrived: spell it out for a few seconds
        m.word_win = m.window;
        m.word_until = steady_ms() + kMenuWordMs;
        fx.cmds.push_back(Cmd::after("menu-word", std::chrono::milliseconds(kMenuWordMs + 20), Pulse{0, false, true}));
    }
    v.menu_word = steady_ms() < m.word_until;
    // Output only moved the bar, or wrote over it (relayout false): what it
    // says is what it said -- its last layout, painted where it goes now:
    // the cost of a row, however many tabs there are. (Spinners of tabs out
    // of sight turn with the listings that say they're busy.)
    const bool same = !relayout && m.bar_cv.width() == m.outer.full().cols && m.bar_cv.height() == 1 && !v.armed &&
                      !v.confirm && !m.open && v.toast == m.bar_toast;
    std::optional<ui::Canvas> shown;
    if (!redraw && !m.open && !m.outer.bar_damaged() && m.bar_cv.width() == m.outer.full().cols && m.bar_cv.height() == 1) shown = m.bar_cv;
    if (!same) {
        m.bar_cv = ui::bar(v, m.outer.full().cols);
        m.bar_toast = std::string(v.toast);
    }
    if (shown) {
        if (const std::string changed = m.bar_cv.render_diff(*shown, m.outer.bar_row()); !changed.empty())
            fx.out += m.outer.ui_begin() + changed + m.outer.ui_end();
        return;
    }
    fx.out += m.outer.ui_begin();
    if (!m.open) fx.out += m.outer.place_bar();  // (the panel hangs off it: it stays put while open)
    fx.out += m.bar_cv.render(m.outer.bar_row());
    fx.out += m.outer.ui_end();
    m.outer.ack_bar();
}

/// How many list rows the menu shows, for `items` rows of it.
int list_rows(const Model& m, int nitems) {
    const bool preview_above = ui::map_shaped(m.mode);
    const int visible_items = m.mode == PanelMode::search ? nitems : ui::map_rows(m.mode, nitems);
    return ui::panel_list_rows(m.panel_h, m.outer.full().cols, visible_items, preview_above);
}

void clamp_selection(Model& m) {
    if (m.mode == PanelMode::keys) return;  // (its scroll is the page's own: the view clamps it)
    if (m.mode == PanelMode::settings) {  // the page scrolls so the selected setting (and its help line) shows
        const int n = static_cast<int>(options().size());
        m.selected = std::clamp(m.selected, 0, n - 1);
        // rows the page has for settings: the panel's body less the status card, headers and file line
        const int body = std::max(3, m.panel_h - 3 - 2 - static_cast<int>(sections().size()) - 1);
        if (m.selected < m.scroll) m.scroll = m.selected;
        if (m.selected >= m.scroll + body) m.scroll = m.selected - body + 1;
        m.scroll = std::clamp(m.scroll, 0, std::max(0, n - 1));
        return;
    }
    if (m.mode == PanelMode::search) {
        refresh_found(m);
        const int nf = static_cast<int>(m.found.size());
        m.selected = std::clamp(m.selected, 0, std::max(0, nf - 1));
        const int rows = list_rows(m, std::max(nf, 1));
        if (m.selected < m.scroll) m.scroll = m.selected;
        if (m.selected >= m.scroll + rows) m.scroll = m.selected - rows + 1;
        m.scroll = std::clamp(m.scroll, 0, std::max(0, nf - rows));
        return;
    }
    const int n = item_count(m);
    m.selected = std::clamp(m.selected, 0, n);  // n = the "new window" row
    const int rows = list_rows(m, item_count(m));
    if (m.selected < m.scroll) m.scroll = m.selected;
    if (m.selected >= m.scroll + rows) m.scroll = m.selected - rows + 1;
    m.scroll = std::clamp(m.scroll, 0, std::max(0, n + 1 - rows));
}

void draw_panel(Model& m, Fx& fx) {
    // Live previews come for one window: the selected row's.
    {
        std::uint32_t want = m.window;
        if (const auto r = resolve(m, m.selected); r.window) want = r.window->id;
        if (want != m.watch_sent) {
            m.watch_sent = want;
            fx.send(proto::Watch{true, want});
        }
    }
    // Like a menu off the bar: drop down below it while the bar floats
    // under short content, open above it once the bar is pinned at the bottom.
    const int pr = m.outer.program_size().rows;
    const int bar = m.outer.bar_row();
    const int below = m.outer.full().rows - 1 - bar, above = bar;
    const bool preview_above = ui::map_shaped(m.mode);  // (naming, renaming, a question, find: the map's shape, kept)
    int want = ui::panel_height(item_count(m), pr, m.outer.full().cols, preview_above);
    if (m.mode == PanelMode::keys) want = std::min(std::max(want, 30), std::max(8, pr));  // logo 11 + keys 8 + mouse 8 + chrome 3
    if (m.mode == PanelMode::settings) want = std::min(std::max(want, 22), std::max(8, pr));  // the biggest section's cards, and the file
    if (preview_above) want = std::min(std::max(want, 16), std::max(8, pr));  // every row the bar doesn't take: the stage above the list
    // The bar floats mid-screen and the panel would get well under what it
    // wants on either side of it (a short prompt mid-screen; settings whose
    // choices wouldn't show): the bar goes to the last row while the panel's
    // open, and it opens above it, whole. (A row or two short, it just drops
    // down from the bar, which stays put.)
    if (!m.panel_pinned && !m.outer.fullscreen() && m.outer.bar_floating() && 3 * std::max(above, below) < 2 * want) {
        m.panel_pinned = true;
        repin(m);
        fx.out += m.outer.place_bar();
        draw_panel(m, fx);
        return;
    }
    int top, h;
    if (below >= want) top = bar + 1, h = want;
    else if (above >= want || above >= below) h = std::min(want, above), top = bar - h;
    else top = bar + 1, h = below;
    bool fresh = false;  // the rows under it are the program's again: draw all of it
    // Rows of yours above zero (what was there before it) can't be given
    // back once covered -- zero never had them. Up into the scrollback first,
    // kept, the way output would take them; the panel gets its full height.
    if (top < m.outer.foreign()) {
        fx.out += m.outer.adopt();
        if (m.panel_h > 0) fresh = true;  // (repainted under it: draw it whole again)
    }
    if (top != m.panel_top || h != m.panel_h) {
        // moved or resized: give back the rows it covered
        if (m.panel_h > 0) fx.out += m.outer.restore_rows(m.panel_top, m.panel_top + m.panel_h - 1);
        m.panel_top = top;
        m.panel_h = h;
        fresh = true;
    }
    clamp_selection(m);
    ui::PanelView v;
    v.windows = &m.windows;
    v.current_window = m.window;
    v.current_tab = m.tab;
    v.selected = m.selected;
    v.scroll = m.scroll;
    v.hover = m.hover;
    v.mode = m.mode;
    v.target = m.target;
    v.input = m.input;
    v.prefix = m.prefix;
    v.now_ms = m.now_ms;
    v.found = &m.found;
    v.accent = m.settings.accent();
    v.accent2 = m.settings.accent2();
    const std::vector<ui::SettingRow> rows = setting_rows(m);
    const std::string spath = Settings::path();
    v.settings = &rows;
    const std::vector<ui::SettingSection> secs = setting_sections(m);
    v.sections = &secs;
    v.settings_path = spath;
    v.settings_problem = m.config_problem;
    ui::Canvas cv = ui::panel(v, m.outer.full().cols, m.panel_h);
    fx.out += fresh ? cv.render(m.panel_top) : cv.render_diff(m.panel_cv, m.panel_top);
    m.panel_cv = std::move(cv);
}

/// Redraw everything zero owns on screen.
void draw(Model& m, Fx& fx) {
    if (m.resize_wait.queries > 0) return;  // (a resize is being measured: after the answer)
    if (m.open) {
        repin(m);  // the bar goes where that wants it, before the panel lays out around it
        if (m.outer.bar_row() != m.outer.want_bar_row()) fx.out += m.outer.ui_begin() + m.outer.place_bar() + m.outer.ui_end();
        fx.out += m.outer.ui_begin();
        draw_panel(m, fx);
        fx.out += m.outer.ui_end();
        fx.out += "\x1b[?25l";  // the panel has the keyboard: no program cursor
    }
    draw_bar(m, fx);
    if (m.open) fx.out += "\x1b[?25l";
}

void toast(Model& m, std::string text, Fx& fx) {
    using namespace std::chrono_literals;
    m.toast = std::move(text);
    fx.cmds.push_back(Cmd::after("toast", 3500ms, Tick{}));
    draw_bar(m, fx);
    if (m.open) fx.out += "\x1b[?25l";
}

}  // namespace zero::client::detail
