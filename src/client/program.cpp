// The client's pure logic: the prefix key, the tab bar, the panel, the mouse.

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <sstream>

#include "zero/client/hosts.hpp"
#include "zero/core/frame_key.hpp"
#include "zero/core/paths.hpp"
#include "zero/sys/sys.hpp"
#include "zero/ui/fuzzy.hpp"

#include <toe/term/paint.hpp>
#include <toe/term/update.hpp>

#include <maya/terminal/replies.hpp>  // the terminal's answers, told apart from typing: maya's

#include "zero/client/client.hpp"
#include "zero/client/keys.hpp"
#include "zero/term/snapshot.hpp"

namespace zero::client {

namespace {

using Cmd = Client::Cmd;
using Model = Client::Model;
using keys::Key;
using keys::Special;
using ui::Hit;
using ui::PanelMode;

constexpr std::size_t kMaxHeld = 8u << 20;

struct Fx {
    std::vector<Cmd> cmds;
    std::string out;  // terminal bytes, flushed as one frame
    void send(proto::ClientMsg m) { cmds.emplace_back(Send{std::move(m)}); }
    Cmd done(Model& m) {
        if (!out.empty()) cmds.emplace_back(WriteTty{m.outer.frame(std::move(out))});
        if (cmds.empty()) return Cmd::none();
        if (cmds.size() == 1) return std::move(cmds.front());
        return Cmd::batch(std::move(cmds));
    }
};

// ── windows and tabs ────────────────────────────────────────────────────────

/// This terminal's window, as the server last described it.
const proto::WindowInfo* my_window(const Model& m) {
    for (const auto& w : m.windows.list)
        if (w.id == m.window) return &w;
    return nullptr;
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
/// The menu's machines, as the view shows them: with what they answered.
std::vector<ui::Machine> machine_rows(const Model& m) {
    std::vector<ui::Machine> out;
    for (const auto& k : m.machines) {
        ui::Machine mc{k.host, k.window, ago_text(k.last_ms), "checking…", {}};
        if (const auto it = m.remote.find(k.host); it != m.remote.end()) {
            if (it->second.status == RemoteState::Status::unreachable) mc.status = "unreachable";
            if (it->second.status == RemoteState::Status::ok) {
                mc.status.clear();
                for (const auto& w : it->second.windows) {
                    std::string d = std::to_string(w.tabs) + (w.tabs == 1 ? " tab" : " tabs");
                    d += w.clients ? " · open" : " · waiting";
                    if (w.active_ms) d += " · " + ago_text(w.active_ms);
                    ui::RemoteWin rw{w.name, d, w.tabs_text, {}};
                    std::uint32_t id = 1;
                    for (const auto& t : w.tab_info) {
                        proto::TabInfo ti;
                        ti.id = id++;
                        ti.label = t.label;
                        ti.cwd = t.cwd;
                        ti.active_ms = 0;
                        for (const auto& line : t.lines) ti.screen.rows.push_back({proto::Run{line}});
                        ti.screen.cols = 80;
                        rw.cards.push_back(std::move(ti));
                    }
                    mc.windows.push_back(std::move(rw));
                }
            }
        }
        out.push_back(std::move(mc));
    }
    return out;
}

std::vector<ui::Item> items(const Model& m) {
    if (m.pick_buffers) return ui::panel_items(m.windows, {}, m.window);  // ⌃B b: this window's shells alone
    return ui::panel_items(m.windows, machine_rows(m));
}
int item_count(const Model& m) { return static_cast<int>(items(m).size()); }

/// The panel row of this terminal's tab.
int current_item(const Model& m) {
    const auto its = items(m);
    for (int i = 0; i < static_cast<int>(its.size()); ++i) {
        if (its[static_cast<std::size_t>(i)].machine >= 0) continue;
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
        if (its[static_cast<std::size_t>(k)].machine >= 0) continue;
        const auto& w = m.windows.list[static_cast<std::size_t>(its[static_cast<std::size_t>(k)].window)];
        const int t = its[static_cast<std::size_t>(k)].tab;
        if (tab && t >= 0 && w.tabs[static_cast<std::size_t>(t)].id == tab->id) return k;
    }
    return -1;
}

struct Resolved {
    const proto::WindowInfo* window = nullptr;
    const proto::TabInfo* tab = nullptr;  // null: the window's own row
    const Known* machine = nullptr;       // a machine row (or one of its windows)
    std::string remote_window;            // ...that window's name
    int frame = -1;                       // a frame of `tab` (its place, 0-based)
    const proto::BufferInfo* shell = nullptr;  // a shell no tab shows on its own
};
Resolved resolve(const Model& m, int item) {
    const auto its = items(m);
    if (item < 0 || item >= static_cast<int>(its.size())) return {};
    const auto& it = its[static_cast<std::size_t>(item)];
    if (it.machine >= 0) {
        Resolved r{nullptr, nullptr, &m.machines[static_cast<std::size_t>(it.machine)], {}};
        if (it.remote >= 0)
            if (const auto st = m.remote.find(r.machine->host); st != m.remote.end() && it.remote < static_cast<int>(st->second.windows.size()))
                r.remote_window = st->second.windows[static_cast<std::size_t>(it.remote)].name;
        return r;
    }
    const auto* w = &m.windows.list[static_cast<std::size_t>(it.window)];
    Resolved r{w, it.tab >= 0 ? &w->tabs[static_cast<std::size_t>(it.tab)] : nullptr, nullptr, {}};
    r.frame = it.frame;
    if (it.shell >= 0) r.shell = &w->buffers[static_cast<std::size_t>(it.shell)];
    return r;
}

/// The shell a row of this window shows (0: none -- a window, another
/// window's row, a machine): a tab's shown shell, a frame's, a hidden one.
std::uint32_t shell_of(const Model& m, int item) {
    const auto r = resolve(m, item);
    if (!r.window || r.window->id != m.window) return 0;
    if (r.shell) return r.shell->id;
    if (r.tab && r.frame >= 0 && r.frame < static_cast<int>(r.tab->frames.size())) return r.tab->frames[static_cast<std::size_t>(r.frame)];
    if (r.tab) return r.tab->focus_shell ? r.tab->focus_shell : r.tab->id;
    return 0;
}

/// The shell in the focused frame of this terminal's tab.
std::uint32_t here_shell(const Model& m) {
    const proto::TabInfo* t = current_tab(m);
    return t ? (t->focus_shell ? t->focus_shell : t->id) : 0;
}

/// Is that shell of this window busy (a program running in it)?
bool shell_running(const Model& m, std::uint32_t id) {
    if (const auto* w = my_window(m)) {
        for (const auto& b : w->buffers)
            if (b.id == id) return b.running;
        for (const auto& t : w->tabs)
            if (t.id == id) return t.running;
    }
    return false;
}

/// How many frames of this window show that shell.
int shell_views(const Model& m, std::uint32_t id) {
    int n = 0;
    if (const auto* w = my_window(m))
        for (const auto& t : w->tabs) {
            if (t.frames.size() > 1) n += static_cast<int>(std::ranges::count(t.frames, id));
            else n += (t.focus_shell ? t.focus_shell : t.id) == id;
        }
    return n;
}

std::string osc_notify(const Model& m, std::string_view title, std::string_view body) {
    std::string t{title}, b{body};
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
        if (static_cast<Opt>(o) == Opt::theme) r.strip = ui::swatch_of(r.picked);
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

void draw(Model& m, Fx& fx);
void repin(Model& m);
void sync_mouse(Model& m, Fx& fx);
std::string unlink(Model& m);
std::string goodbye(Model& m);
std::string reset_pointer(Model& m);
int sel_last_row(const Model& m);
void draw_bar(Model& m, Fx& fx, bool relayout = true);
void toast(Model& m, std::string text, Fx& fx);
void close_panel(Model& m, Fx& fx);
void end_scroll(Model& m, Fx& fx);
void begin_find(Model& m, Fx& fx);
void open_panel(Model& m, Fx& fx, PanelMode mode = PanelMode::list, bool shell_picker = false);

/// The menu as a stage (the window behind a floating list): when zero has
/// the window anyway -- fullscreen mode, or panes -- and it's big enough.
bool stage_ok(const Model& m) {
    return (m.settings.fullscreen() || m.split) && ui::can_stage(m.outer.full().cols, m.outer.program_size().rows);
}

// ── the theme ─────────────────────────────────────────────────────────────
//
// Every colour zero draws comes from ui::pal(). A new theme isn't swapped
// in: the palette slides from the old one to the new over a few frames, so
// the bar and the menu change colour like a page turning, not a flash.

constexpr int kThemeSteps = 8;
constexpr auto kThemeFrame = std::chrono::milliseconds(22);

/// Show theme `i` (the setting, or the gallery's preview): faded in with
/// motion on, at once without.
void show_theme(Model& m, int i, Fx& fx) {
    if (i == m.theme_shown && m.theme_fade == 0) return;
    m.theme_shown = i;
    m.theme_to = ui::palette_of(i);
    if (!m.settings.motion()) {
        ui::use_palette(m.theme_to);
        m.theme_fade = 0;
        return draw(m, fx);
    }
    m.theme_from = ui::pal();  // (from wherever a fade under way had got to)
    m.theme_fade = kThemeSteps;
    fx.cmds.push_back(Cmd::after("theme", kThemeFrame, ThemeStep{}));
}

/// The gallery's list for what's typed: every theme whose name has it, in order.
void filter_themes(Model& m) {
    m.theme_list.clear();
    const auto& all = ui::themes();
    for (std::size_t i = 0; i < all.size(); ++i)
        if (m.input.empty() || ui::fuzzy(all[i].name, m.input)) m.theme_list.push_back(static_cast<int>(i));
    if (!m.input.empty())  // typed: best matches first (the order of the rest kept)
        std::ranges::stable_sort(m.theme_list, [&](int a, int b) {
            return ui::fuzzy(all[static_cast<std::size_t>(a)].name, m.input)->score > ui::fuzzy(all[static_cast<std::size_t>(b)].name, m.input)->score;
        });
}

/// Gallery rows that fit (as the panel lays it out: less the filter line).
int theme_rows(const Model& m) { return std::max(1, (m.staged ? std::min(m.panel_h - 1, 24) : m.panel_h) - 4); }

void theme_select(Model& m, int sel, Fx& fx) {
    const int n = static_cast<int>(m.theme_list.size());
    m.selected = n ? std::clamp(sel, 0, n - 1) : 0;
    const int rows = theme_rows(m);
    if (m.selected < m.scroll) m.scroll = m.selected;
    if (m.selected >= m.scroll + rows) m.scroll = m.selected - rows + 1;
    m.scroll = std::clamp(m.scroll, 0, std::max(0, n - rows));
    if (n) show_theme(m, m.theme_list[static_cast<std::size_t>(m.selected)], fx);  // try it on
    draw(m, fx);
}

void open_themes(Model& m, Fx& fx) {
    if (!m.open) open_panel(m, fx);
    m.mode = PanelMode::themes;
    m.input.clear();
    m.hover = {};
    filter_themes(m);
    m.scroll = 0;
    const auto it = std::ranges::find(m.theme_list, m.settings.theme());
    theme_select(m, it == m.theme_list.end() ? 0 : static_cast<int>(it - m.theme_list.begin()), fx);
    const int rows = theme_rows(m), n = static_cast<int>(m.theme_list.size());
    m.scroll = std::clamp(m.selected - rows / 2, 0, std::max(0, n - rows));  // the current one in the middle
    draw(m, fx);
}

void change_setting(Model& m, Opt o, int i, Fx& fx);

/// Leave the gallery: `keep` the one tried on (saved), or go back to the saved one.
void close_themes(Model& m, bool keep, Fx& fx) {
    const int tried = m.theme_shown;
    m.mode = PanelMode::settings;
    m.input.clear();
    m.hover = {};
    m.selected = static_cast<int>(Opt::theme);
    m.scroll = 0;
    if (keep && tried != m.settings.theme()) return change_setting(m, Opt::theme, tried, fx);
    show_theme(m, m.settings.theme(), fx);
    draw(m, fx);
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
    m.outer.set_pinned(want || m.settings.pinned() || (m.open && (m.staged || m.zoom)));
    if (m.outer.fullscreen() == want) return;
    end_scroll(m, fx);
    fx.out += m.outer.set_fullscreen(want);
    draw_bar(m, fx);
}

/// Wake on the next minute while the clock shows.
void schedule_clock(const Model& m, Fx& fx) {
    if (!m.settings.clock()) return;
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
    fx.cmds.push_back(Cmd::after("clock", std::chrono::milliseconds(60'000 - ms % 60'000 + 20), Pulse{}));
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

/// zero's theme as the server needs it (the tab-switch divider): the theme
/// being shown at the end of any fade, and the accent setting in it.
proto::Look look(const Model& m) {
    if (ui::colors_256()) return {};  // (24-bit only: the divider takes the terminal's own colours)
    const ui::Palette p = ui::palette_of(m.settings.theme());
    const auto a = ui::accent_in(p, m.settings.value(Opt::accent));
    return {a.a, a.b, p.crust, p.surface1, p.overlay1};
}

/// Apply what setting `o` now says: the parts of zero that follow it change now.
void apply_setting(Model& m, Opt o, Fx& fx) {
    switch (o) {
        case Opt::prefix:
            if (!m.prefix_forced) m.prefix = m.settings.prefix();
            break;
        case Opt::bar: repin(m); break;
        case Opt::mode: {
            // switch now: the panel off, the terminal over, the bar redrawn
            const bool was_open = m.open;
            const auto mode = m.mode;
            const int selected = m.selected, scroll = m.scroll;  // (reopening picks the window's row: keep the setting's)
            close_panel(m, fx);
            ensure_mode(m, fx);
            fx.send(proto::SetMode{m.settings.fullscreen()});  // (the server repaints the tab for it)
            if (was_open) {
                open_panel(m, fx, mode == PanelMode::settings ? PanelMode::settings : PanelMode::list);
                if (mode == PanelMode::settings) {
                    m.selected = selected, m.scroll = scroll;
                    draw(m, fx);
                }
            }
            break;
        }
        case Opt::clock: schedule_clock(m, fx); break;
        case Opt::theme:
            show_theme(m, m.settings.theme(), fx);
            fx.send(look(m));
            break;
        case Opt::accent: fx.send(look(m)); break;
        case Opt::mouse:
        case Opt::wheel:
            m.lent = false;
            sync_mouse(m, fx);
            break;
        default: break;
    }
}

/// Pick choice `i` of setting `o`: apply it now, save it, say so.
void change_setting(Model& m, Opt o, int i, Fx& fx) {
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

/// The bar's window chip: a light crosses it when a window opens -- you
/// attach, or switch to another -- so you see where you landed.
constexpr std::int64_t kChipShineMs = 650;
constexpr std::int64_t kMenuWordMs = 8000;  // how long the bar says "⌃B menu" after a window opens
/// Focus takes a shared tab's size only once it stays this long (alt-tabbing
/// past a terminal doesn't reflow the tab in every one); a key takes it at once.
constexpr std::int64_t kFocusStaysMs = 600;
constexpr auto kChipFrame = std::chrono::milliseconds(33);
std::int64_t steady_ms();

float chip_shine(Model& m, Fx& fx) {
    if (!m.settings.motion() || m.window == 0) return -1.f;
    const std::int64_t now = steady_ms();
    if (m.window != m.chip_win) {
        m.chip_win = m.window;
        m.chip_at = now;
        fx.cmds.push_back(Cmd::after("chip-shine", kChipFrame, BarShine{}));
    }
    if (m.chip_at == 0 || now - m.chip_at >= kChipShineMs) return -1.f;
    const float f = static_cast<float>(now - m.chip_at) / static_cast<float>(kChipShineMs);
    return f * f * (3.f - 2.f * f);
}

void draw_bar(Model& m, Fx& fx, bool relayout) {
    repin(m);  // wherever it belongs now (history shown, menu staged, ...)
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
    char clock[8] = "";
    if (m.settings.clock()) {
        const std::time_t now = std::time(nullptr);
        const std::tm tm = paths::local_time(now);
        std::strftime(clock, sizeof clock, "%H:%M", &tm);
    }
    v.clock = clock;
    v.armed = m.armed && !m.open;
    v.confirm = confirming(m);
    if (!v.confirm) m.confirm_tab = 0;  // (it ended by itself meanwhile: nothing to ask)
    if (v.confirm) v.armed = false;
    v.confirm_frame = m.confirm_frame;
    if (const auto* w = my_window(m)) {
        v.confirm_keep = w->tabs.size() > 1;
        for (const auto& b : w->buffers) v.hidden += b.shown == 0;
    }
    v.nested = current_tab(m) && current_tab(m)->nested;
    v.split_only_hidden = !m.split;
    if (m.picking_frame)
        if (const auto* t = current_tab(m)) v.picking = t->panes;
    v.drag_from = m.tab_drag_active ? m.tab_drag : -1;
    v.drag_to = m.tab_drag_active ? m.tab_drop : -1;
    v.shine = chip_shine(m, fx);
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
    const bool same = !relayout && m.bar_cv.width() == m.outer.full().cols && m.bar_cv.height() == 1 && v.shine < 0.f && !v.armed &&
                      !v.confirm && !m.open && v.toast == m.bar_toast;
    if (!same) {
        m.bar_cv = ui::bar(v, m.outer.full().cols);
        m.bar_toast = std::string(v.toast);
    }
    fx.out += m.outer.ui_begin();
    if (!m.open) fx.out += m.outer.place_bar();  // (the panel hangs off it: it stays put while open)
    fx.out += m.bar_cv.render(m.outer.bar_row());
    fx.out += m.outer.ui_end();
    m.outer.ack_bar();
}

void refresh_found(Model& m);

/// How many list rows the menu shows, for `items` rows of it.
int list_rows(const Model& m, int nitems) {
    if (m.staged) {
        // a window's row selected: its cards take the room, the list is compact (as ui::staged draws it)
        bool compact = false;
        if (m.mode == PanelMode::list && !m.zoom) {
            const auto its = items(m);
            if (m.selected >= 0 && m.selected < static_cast<int>(its.size()))
                compact = its[static_cast<std::size_t>(m.selected)].is_window();
        }
        return std::max(1, ui::stage_card(m.outer.full().cols, m.panel_h, nitems, compact).h - 3);
    }
    const bool preview_above = m.pick_buffers || m.mode == PanelMode::list;
    const int visible_items = nitems + ((m.mode == PanelMode::list && !m.pick_buffers) ? 1 : 0);
    return ui::panel_list_rows(m.panel_h, m.outer.full().cols, visible_items, preview_above);
}

void clamp_selection(Model& m) {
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
    if (m.mode == PanelMode::themes) {  // the gallery: its own list (not the windows')
        const int n = static_cast<int>(m.theme_list.size());
        const int rows = theme_rows(m);
        m.selected = std::clamp(m.selected, 0, std::max(0, n - 1));
        if (m.selected < m.scroll) m.scroll = m.selected;
        if (m.selected >= m.scroll + rows) m.scroll = m.selected - rows + 1;
        m.scroll = std::clamp(m.scroll, 0, std::max(0, n - rows));
        return;
    }
    const int n = item_count(m);
    m.selected = std::clamp(m.selected, 0, n);  // n = the "new window" row
    const int rows = list_rows(m, item_count(m));
    if (m.selected < m.scroll) m.scroll = m.selected;
    if (m.selected >= m.scroll + rows) m.scroll = m.selected - rows + 1;
    m.scroll = std::clamp(m.scroll, 0, std::max(0, n + 1 - rows));
}

/// The menu's fade: this many frames, one every kFadeFrame.
constexpr int kFadeSteps = 4;
constexpr auto kFadeFrame = std::chrono::milliseconds(16);

/// Fade the menu in from the dark (the Motion setting allowing).
void start_fade(Model& m, Fx& fx) {
    if (!m.settings.motion()) return;
    m.anim = kFadeSteps;
    fx.cmds.push_back(Cmd::after("fade", kFadeFrame, Frame{}));  // (keyed: a new fade replaces one under way)
}

/// The help screen's logo: a band of light crosses it as it opens, then
/// again every few seconds while it's up (the Motion setting allowing).
std::int64_t steady_ms();
constexpr std::int64_t kShineMs = 1100, kShineEvery = 5200;
constexpr auto kShineFrame = std::chrono::milliseconds(33);

float shine_now(Model& m, Fx& fx) {
    if (m.mode != PanelMode::keys || !m.settings.motion()) {
        m.shine_at = 0;
        return -1.f;
    }
    const std::int64_t now = steady_ms();
    if (m.shine_at == 0) {
        m.shine_at = now;
        fx.cmds.push_back(Cmd::after("shine", kShineFrame, Shine{}));
    }
    const std::int64_t t = (now - m.shine_at) % kShineEvery;
    if (t >= kShineMs) return -1.f;
    const float f = static_cast<float>(t) / static_cast<float>(kShineMs);
    return f * f * (3.f - 2.f * f);  // smoothstep: eases in and out
}

void draw_panel(Model& m, Fx& fx) {
    if (m.staged && m.zoom) {  // the staged preview is already full size
        m.zoom = false;
        m.zoom_win = m.zoom_parent = -1;
    }
    // Live previews come for one window: the menu is looking at the zoomed window, else the selected row's.
    {
        std::uint32_t want = m.window;
        if (m.pick_buffers) want = m.window;  // the shell picker: this window's shells
        else if (m.zoom_win >= 0 && m.zoom_win < static_cast<int>(m.windows.list.size())) want = m.windows.list[static_cast<std::size_t>(m.zoom_win)].id;
        else if (const auto r = resolve(m, m.selected); r.window) want = r.window->id;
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
    const bool preview_above = m.pick_buffers || m.mode == PanelMode::list;
    int want = ui::panel_height(item_count(m), pr, m.outer.full().cols, preview_above);
    if (m.mode == PanelMode::keys) want = std::min(std::max(want, 30), std::max(8, pr - 1));  // logo 11 + keys 8 + mouse 8 + chrome 3
    if (m.mode == PanelMode::settings) want = std::min(std::max(want, 22), std::max(8, pr - 1));  // the biggest section's cards, and the file
    if (m.mode == PanelMode::themes) want = std::min(std::max(want, 24), std::max(8, pr - 1));
    if (m.zoom && m.mode == PanelMode::list) want = std::max(8, pr - 1);  // zoomed: as big as the screen allows
    if (preview_above) want = std::min(std::max(want, 16), std::max(8, pr - 1));  // fill rows with a live preview above the list
    int top, h;
    if (m.staged || (m.zoom && m.mode == PanelMode::list)) top = 0, h = pr;  // the stage, or zoomed: every row above the bar
    else if (below >= want) top = bar + 1, h = want;
    else if (above >= want || above >= below) h = std::min(want, above), top = bar - h;
    else top = bar + 1, h = below;
    bool fresh = false;  // the rows under it are the program's again: draw all of it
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
    v.zoom = m.zoom;
    v.zoom_window = m.zoom ? m.zoom_win : -1;
    v.zoom_parent = m.zoom && m.zoom_parent >= 0;
    v.found = &m.found;
    v.pick_buffers = m.pick_buffers;
    v.here_shell = here_shell(m);
    const std::vector<ui::Machine> mrows = machine_rows(m);
    v.machines = &mrows;
    v.accent = m.settings.accent();
    v.accent2 = m.settings.accent2();
    const std::vector<ui::SettingRow> rows = setting_rows(m);
    const std::string spath = Settings::path();
    v.settings = &rows;
    const std::vector<ui::SettingSection> secs = setting_sections(m);
    v.sections = &secs;
    v.themes = &m.theme_list;
    v.theme_saved = m.settings.theme();
    v.settings_path = spath;
    v.settings_problem = m.config_problem;
    v.term_name = m.term_name;
    v.native_state = m.native == Model::Native::none || !m.settings.mouse() ? 0
                     : m.kitty == Model::KittyRc::ok ? 3
                     : m.kitty == Model::KittyRc::asking ? 2
                                                         : 1;
    v.stage = m.staged;
    proto::ScreenShot here;  // the terminal's own screen, including inline shell-picker previews
    if (m.staged || m.pick_buffers) here = term::screen_shot(*m.outer.model(), m.outer.program_size().rows, m.outer.full().cols);
    v.here = &here;
    v.shine = shine_now(m, fx);
    ui::Canvas cv = ui::panel(v, m.outer.full().cols, m.panel_h);
    if (m.anim > 0) {  // fading in: from the dark, quickly at first, settling (ease-out)
        const float f = static_cast<float>(m.anim) / static_cast<float>(kFadeSteps);
        cv.shade(0, 0, cv.width(), cv.height(), ui::pal().crust, 0.8f * f * f);
    }
    fx.out += fresh ? cv.render(m.panel_top) : cv.render_diff(m.panel_cv, m.panel_top);
    m.panel_cv = std::move(cv);
}

/// Redraw everything zero owns on screen.
void draw(Model& m, Fx& fx) {
    if (m.open) {
        repin(m);  // zoomed in or out meanwhile: the bar goes where that wants it, before the panel lays out around it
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
std::string osc52(std::string_view text) {
    static constexpr char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out = "\x1b]52;c;";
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
void copy(Model& m, std::string text, Fx& fx) {
    fx.out += osc52(text);
    m.clip = text;
    fx.cmds.emplace_back(Clipboard{std::move(text)});
}

void open_panel(Model& m, Fx& fx, PanelMode mode, bool shell_picker) {
    m.keys_direct = !m.open && (mode == PanelMode::keys || mode == PanelMode::settings);
    if (!m.open) {
        m.open = true;
        m.selected = current_item(m);
        m.scroll = 0;
        m.panel_h = 0;
        m.hover = {};
        m.bar_hover = {};
        fx.out += unlink(m);  // (before the panel covers its row)
        fx.out += clear_selection(m);
        // fullscreen normally stages the selected tab behind the menu; the shell picker instead overlays its preview above the list.
        m.staged = stage_ok(m) && !shell_picker;
        if (m.staged) {
            fx.out += m.outer.adopt();  // the rows from before zero: up into your scrollback, kept
            m.outer.set_pinned(true);
        }
        fx.out += m.outer.ui_begin() + m.outer.place_bar() + m.outer.ui_end();  // settle the bar first
        fx.out += m.outer.set_capture(true);
        end_scroll(m, fx);             // one thing over the program's rows at a time
        m.machines = load_hosts();     // where zero ssh has taken you, freshly
        for (const auto& k : m.machines) {  // and what's there now (answers come in as they come)
            auto& st = m.remote[k.host];
            if (st.status == RemoteState::Status::asking && st.asked_ms) continue;
            if (m.now_ms - st.asked_ms < 15'000 && st.asked_ms) continue;  // asked a moment ago
            st.asked_ms = m.now_ms ? m.now_ms : 1;
            if (st.status != RemoteState::Status::ok) st.status = RemoteState::Status::asking;
            fx.cmds.emplace_back(Probe{k.host});
            // ssh gives up by itself (ConnectTimeout, ServerAlive); this is
            // the backstop, a timer of the loop's
            fx.cmds.push_back(Cmd::after("probe:" + k.host, std::chrono::seconds(10), ProbeLate{k.host}));
        }
        fx.send(proto::Watch{true});  // live screen previews while the panel is open
        m.watch_sent = 0;  // (draw_panel names the window it looks at)
        fx.send(proto::List{});
        start_fade(m, fx);
    }
    m.mode = mode;
    settle_input(m, fx);
    draw(m, fx);
}

/// Where the bar sits: on the last row while something takes the whole
/// window (the stage, a zoomed tab, fullscreen mode, panes), else inline.
void repin(Model& m) {
    m.outer.set_pinned((m.open && (m.staged || m.zoom)) || m.history || m.settings.fullscreen() || m.split || m.settings.pinned());
}

void close_panel(Model& m, Fx& fx) {
    if (!m.open) return;
    m.open = false;
    m.mode = PanelMode::list;
    m.pick_buffers = false;
    m.rename_direct = false;
    m.input.clear();
    m.target = -1;
    m.hover = {};
    m.anim = 0;
    m.zoom = false;
    m.zoom_win = m.zoom_parent = -1;
    if (m.outer.covered()) {  // zoomed inline: off the cover, your screen exactly as it was
        fx.out += m.outer.set_covered(false);
        m.panel_h = 0;
    }
    fx.out += m.outer.ui_begin();
    if (m.panel_h > 0) fx.out += m.outer.restore_rows(m.panel_top, m.panel_top + m.panel_h - 1);
    fx.out += m.outer.ui_end();
    m.panel_h = 0;
    m.panel_cv = {};
    m.staged = false;
    repin(m);
    fx.send(proto::Watch{false});
    for (auto& w : m.windows.list)  // the previews are stale now: drop them
        for (auto& t : w.tabs) t.screen = {};
    if (!m.settings.mouse()) fx.out += reset_pointer(m) + m.outer.set_capture(false);  // the terminal keeps the mouse
    // What the program wrote meanwhile, now that its rows are uncovered
    // (unless the history view still covers them: it delivers it).
    if (!m.held_output.empty() && !m.history) {
        fx.out += m.outer.program(m.held_output);
        m.held_output.clear();
    }
    draw_bar(m, fx);
}

void note_target(Model& m, int item);
int target_item(const Model& m);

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
void go_to_machine(Model& m, const Known& k, Fx& fx, std::string window = {});

void open_item(Model& m, int item, Fx& fx) {
    const auto r = resolve(m, item);
    if (r.machine) return go_to_machine(m, *r.machine, fx, r.remote_window);
    if (!r.window) return;
    close_panel(m, fx);
    if (r.window->id != m.window) fx.send(proto::Open{r.window->name});
    if (r.tab && r.tab->id != m.tab) fx.send(proto::SelectTab{r.tab->id});
    if (r.frame >= 0) fx.send(proto::FocusFrame{0, static_cast<std::uint8_t>(r.frame + 1)});  // a frame: that tab, keys to it
    if (r.shell && r.window->id == m.window) fx.send(proto::ShowBuffer{r.shell->id, 0});  // a shell: here, in this frame
}

/// ↵ on a machine: hand this terminal to `zero ssh` there -- into the
/// window you were in. Your windows here keep running; come back with `zero`.
void go_to_machine(Model& m, const Known& k, Fx& fx, std::string window) {
    const std::string host = k.host;
    if (window.empty()) window = k.window;  // the machine itself: the window you were in
    close_panel(m, fx);
    std::string bye = fx.out.empty() ? std::string{} : m.outer.frame(std::exchange(fx.out, {}));
    std::vector<std::string> argv = {sys::self_exe(), "ssh", host};
    if (!window.empty()) argv.push_back(window);
    fx.cmds.emplace_back(Farewell{"→ " + host + " · your windows here keep running", bye + goodbye(m), std::move(argv)});
    fx.cmds.push_back(Cmd::quit(0));
}

/// Zoomed: move the selection to the next (dir +1) / previous tab row,
/// of any window, skipping window rows (they'd show a tab twice).
void step_tab(Model& m, int dir) {
    const auto its = items(m);
    const int n = static_cast<int>(its.size());
    if (n == 0) return;
    int i = std::clamp(m.selected, 0, n - 1);
    for (int k = 0; k < n; ++k) {
        i = (i + dir + n) % n;
        if (its[static_cast<std::size_t>(i)].is_tab()) break;
    }
    m.selected = i;
}

/// Select window `w`'s shown tab (its first, if none is).
void focus_window(Model& m, int w) {
    const auto its = items(m);
    int first = -1;
    for (int i = 0; i < static_cast<int>(its.size()); ++i) {
        const auto& it = its[static_cast<std::size_t>(i)];
        if (it.window != w || !it.is_tab()) continue;
        if (first < 0) first = i;
        if (m.windows.list[static_cast<std::size_t>(w)].tabs[static_cast<std::size_t>(it.tab)].id == m.windows.list[static_cast<std::size_t>(w)].active)
            return void(m.selected = i);
    }
    if (first >= 0) m.selected = first;
}

/// The list row of window `w` itself.
int window_row(const Model& m, int w) {
    const auto its = items(m);
    for (int i = 0; i < static_cast<int>(its.size()); ++i)
        if (its[static_cast<std::size_t>(i)].window == w && its[static_cast<std::size_t>(i)].is_window() && its[static_cast<std::size_t>(i)].machine < 0) return i;
    return 0;
}

/// Zoom in on (or back out of) the selected row: it takes the whole window,
/// whatever the menu was (the bar goes to the last row meanwhile). A tab:
/// its screen, full size. A window of several tabs: every one of them, as
/// big cards the arrow keys walk.
void set_zoom(Model& m, bool on, Fx& fx) {
    if (on && m.mode != PanelMode::list) return;
    if (on && m.staged) {
        m.zoom = false;
        m.zoom_win = m.zoom_parent = -1;
        return draw(m, fx);  // the staged preview is already full size
    }
    if (on == m.zoom) return draw(m, fx);
    m.zoom = on;
    m.hover = {};
    if (!on && m.zoom_win >= 0) m.selected = window_row(m, m.zoom_win);  // back on the list: on the window you were looking at
    m.zoom_win = m.zoom_parent = -1;
    if (on) {
        const auto its = items(m);
        const int n = static_cast<int>(its.size());
        const bool on_window = m.selected >= 0 && m.selected < n && its[static_cast<std::size_t>(m.selected)].is_window() &&
                               its[static_cast<std::size_t>(m.selected)].machine < 0 && its[static_cast<std::size_t>(m.selected)].window >= 0;
        if (on_window && m.windows.list[static_cast<std::size_t>(its[static_cast<std::size_t>(m.selected)].window)].tabs.size() > 1) {
            m.zoom_win = its[static_cast<std::size_t>(m.selected)].window;  // a window: its tabs, as cards
            focus_window(m, m.zoom_win);
        } else if (on_window) {
            focus_window(m, its[static_cast<std::size_t>(m.selected)].window);  // one tab: that's the window
        } else if (m.selected >= n || its[static_cast<std::size_t>(m.selected)].is_window()) {
            step_tab(m, 1);  // "new window" (or a machine): the first tab
        }
    }
    if (on) start_fade(m, fx);  // the tab rises out of the dark
    // the whole window, for a moment: inline, on the terminal's alternate
    // screen -- yours (and its scrollback) isn't touched by a line, and comes
    // back exactly as it was
    if (on) {
        const std::string cover = m.outer.set_covered(true);
        fx.out += cover.empty() ? m.outer.adopt() : cover;
        if (!cover.empty()) m.panel_cv = {};
    } else if (m.outer.covered()) {
        fx.out += m.outer.set_covered(false);
        m.panel_cv = {};
        m.panel_h = 0;
    }
    draw(m, fx);  // (which moves the bar to the bottom, or back)
}

/// Zoomed on a window: the arrow keys walk its cards as they're laid out
/// (←→ one, ↑↓ a row), clamped to the window's tabs.
void grid_step(Model& m, int dx, int dy) {
    const auto its = items(m);
    if (m.zoom_win < 0 || m.zoom_win >= static_cast<int>(m.windows.list.size())) return;
    std::vector<int> tabs;  // the window's tab items, in order
    int at = 0;
    for (int i = 0; i < static_cast<int>(its.size()); ++i)
        if (its[static_cast<std::size_t>(i)].window == m.zoom_win && its[static_cast<std::size_t>(i)].is_tab() &&
            its[static_cast<std::size_t>(i)].machine < 0) {
            if (i == m.selected) at = static_cast<int>(tabs.size());
            tabs.push_back(i);
        }
    if (tabs.empty()) return;
    const auto a = ui::zoom_grid_area(m.outer.full().cols, m.outer.program_size().rows);
    const int cols = std::max(1, ui::grid_shape(static_cast<int>(tabs.size()), a.w, a.h).cols);
    const int total = static_cast<int>(tabs.size());
    int next = at + dx + dy * cols;
    if (dy > 0 && next >= total && at / cols < (total - 1) / cols) next = total - 1;  // the row below is short: its last card
    if (dy != 0 && (next < 0 || next >= total)) next = at;  // (off the grid: stay)
    next = std::clamp(next, 0, total - 1);
    m.selected = tabs[static_cast<std::size_t>(next)];
}

/// Zoomed on one tab: the next / previous one -- of its window, when you
/// came to it from that window's cards; of any window otherwise.
void zoom_step(Model& m, int dir) {
    if (m.zoom_parent < 0) return step_tab(m, dir);
    const auto its = items(m);
    std::vector<int> tabs;
    int at = 0;
    for (int i = 0; i < static_cast<int>(its.size()); ++i)
        if (its[static_cast<std::size_t>(i)].window == m.zoom_parent && its[static_cast<std::size_t>(i)].is_tab() &&
            its[static_cast<std::size_t>(i)].machine < 0) {
            if (i == m.selected) at = static_cast<int>(tabs.size());
            tabs.push_back(i);
        }
    if (tabs.empty()) return;
    const int n = static_cast<int>(tabs.size());
    m.selected = tabs[static_cast<std::size_t>((at + dir + n) % n)];
}

/// The keys while zoomed. On a window's cards: the arrows walk them, ⇥
/// the next window, ⌃Z looks closer, ↵ opens, esc goes back to the list.
/// On one tab: ←→↑↓ flip through the tabs, ↵ opens, ⌃Z/esc step back out
/// (to the window's cards, if that's where you came from). True: handled.
bool zoom_key(Model& m, const Key& k, bool esc, Fx& fx) {
    const bool up = k.special == Special::up || k.cp == U'k', down = k.special == Special::down || k.cp == U'j';
    const bool left = k.special == Special::left || k.cp == U'h', right = k.special == Special::right || k.cp == U'l';
    m.hover = {};
    if (m.zoom_win >= 0) {
        if (left || right || up || down) {
            grid_step(m, left ? -1 : right ? 1 : 0, up ? -1 : down ? 1 : 0);
            return draw(m, fx), true;
        }
        if (k.special == Special::tab || k.special == Special::backtab) {  // the next window (of more than one tab, or any)
            const int nw = static_cast<int>(m.windows.list.size());
            if (nw > 1) {
                const int dir = k.special == Special::tab ? 1 : -1;
                m.zoom_win = (m.zoom_win + dir + nw) % nw;
                focus_window(m, m.zoom_win);
                start_fade(m, fx);
            }
            return draw(m, fx), true;
        }
        if (k.ctrl && k.cp == U'z') {  // closer: this tab, full size (esc comes back here)
            m.zoom_parent = std::exchange(m.zoom_win, -1);
            start_fade(m, fx);
            return draw(m, fx), true;
        }
        if (esc) return set_zoom(m, false, fx), true;
        return false;  // (↵ and the rest: as on the list)
    }
    if (left || right || up || down || k.special == Special::tab || k.special == Special::backtab) {
        zoom_step(m, (left || up || k.special == Special::backtab) ? -1 : 1);
        return draw(m, fx), true;
    }
    if (esc || (k.ctrl && k.cp == U'z')) {
        if (m.zoom_parent >= 0) {  // back to the window's cards, on this one
            m.zoom_win = std::exchange(m.zoom_parent, -1);
            return draw(m, fx), true;
        }
        return set_zoom(m, false, fx), true;
    }
    if (k.cp == U' ') return true;  // Space is not a zoom toggle
    return false;
}

/// Remember what row `item` is (a tab, a window, a machine), so the
/// confirm or rename that follows acts on it even if rows move meanwhile.
void note_target(Model& m, int item) {
    m.target = item;
    m.target_tab = 0;
    m.target_frame = -1;
    m.target_shell = 0;
    m.target_window.clear();
    m.target_host.clear();
    const auto r = resolve(m, item);
    if (r.shell) m.target_shell = r.shell->id;
    else if (r.tab) m.target_tab = r.tab->id, m.target_frame = r.frame;
    else if (r.window) m.target_window = r.window->name;
    else if (r.machine) m.target_host = r.machine->host;
}

/// Where that row is now (-1: gone).
int target_item(const Model& m) {
    const auto its = items(m);
    for (int i = 0; i < static_cast<int>(its.size()); ++i) {
        const auto r = resolve(m, i);
        if (m.target_shell && r.shell && r.shell->id == m.target_shell) return i;
        if (m.target_tab && r.tab && r.tab->id == m.target_tab && r.frame == m.target_frame) return i;
        if (!m.target_window.empty() && r.window && !r.tab && r.window->name == m.target_window) return i;
        if (!m.target_host.empty() && r.machine && r.remote_window.empty() && r.machine->host == m.target_host) return i;
    }
    return -1;
}

/// Close a panel row's tab or window (after the confirm).
std::string prefix_label(char prefix);
void close_item(Model& m, int item, Fx& fx, bool keep = false) {
    const auto r = resolve(m, item);
    m.mode = PanelMode::list;
    m.target = -1;
    if (r.machine && !r.remote_window.empty()) return draw(m, fx);  // (a window over there: not ours to close from here)
    if (r.machine) {  // ✕ on a machine: forget it
        const std::string host = r.machine->host;
        forget_host(host);
        m.machines = load_hosts();
        toast(m, "forgot " + host, fx);
        return draw(m, fx);
    }
    if (!r.window) return;
    if (r.shell) {  // ✕ on a hidden shell: it ends
        fx.send(proto::EndShell{r.shell->id});
        toast(m, "ended " + r.shell->label, fx);
        return draw(m, fx);
    }
    if (r.tab && r.frame >= 0) {  // ✕ on a frame: that frame goes
        fx.send(proto::CloseFrame{keep, r.tab->id, static_cast<std::uint8_t>(r.frame + 1)});
        toast(m, keep ? "closed the frame · its shell runs on, hidden" : "closed the frame", fx);
        return draw(m, fx);
    }
    if (r.tab) {
        const std::string what = r.tab->label;
        keep = keep && r.tab->ends > 0 && r.window->tabs.size() > 1;
        fx.send(proto::Close{r.tab->id, {}, keep});
        toast(m, keep ? "closed tab " + what + " · its shell runs on, hidden · " + prefix_label(m.prefix) + " b shows it" : "closed tab " + what, fx);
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
    static constexpr std::string_view shells[] = {"bash", "zsh", "fish", "sh", "dash", "nu", "elvish", "xonsh", "ksh", "tcsh"};
    const bool shell = t.program.empty() || std::ranges::find(shells, t.program) != std::end(shells);
    return t.running || t.alt_screen || !shell;
}

/// "⌃B", as the bar writes this terminal's prefix.
std::string prefix_label(char prefix) { return std::string("⌃") + static_cast<char>(prefix - 32); }

/// After a close that ended nothing: where its shell is still shown.
std::string lives_where(const Model& m, const proto::TabInfo& tab) {
    if (const auto* w = my_window(m))
        for (std::size_t i = 0; i < w->tabs.size(); ++i) {
            const auto& o = w->tabs[i];
            if (o.id != tab.id && (o.shows == tab.id || o.focus_shell == tab.focus_shell ||
                                   std::ranges::find(o.frames, tab.focus_shell ? tab.focus_shell : tab.id) != o.frames.end()))
                return tab.label + " lives on in tab " + std::to_string(i + 1);
        }
    if (tab.lives_on > 0) return tab.label + " lives on in another tab";
    return tab.label + " lives on, hidden · " + prefix_label(m.prefix) + " b";
}

/// Act on a clicked (or Enter-ed) target.
void run_action(Model& m, keys::Action a, Fx& fx);
void begin_search(Model& m, Fx& fx);
void run_found(Model& m, int i, Fx& fx);
void setup_native(Model& m, Fx& fx);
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
            if (m.pick_buffers) {  // ⌃B b: show that shell in this frame
                if (const std::uint32_t id = shell_of(m, t.index)) {
                    close_panel(m, fx);
                    fx.send(proto::ShowBuffer{id, 0});
                }
                break;
            }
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
            if (r.shell || r.frame >= 0) break;  // (frames and shells: no names of their own here)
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
            m.rename_direct = direct;  // (⌃B ,: done or esc, and you're back where you were)
            break;
        }
        case Hit::tab_close: {  // the ✕ on a bar tab
            const auto* tab = tab_at(m, t.index);
            if (!tab) break;
            const auto policy = m.settings.confirm();
            if (tab->ends == 0 || policy == "never" || (policy == "busy" && !tab->ends_busy && !(tab->panes <= 1 && tab_is_busy(*tab)))) {
                if (tab->ends == 0) toast(m, "closed " + tab->label + " · " + lives_where(m, *tab), fx);
                fx.send(proto::Close{tab->id, {}});
                fx.send(proto::List{});
                m.bar_hover = {};
                break;
            }
            if (!m.open) {
                // closed from the bar (its ✕, a middle click, ⌃B x): the bar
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
        case Hit::bar_close_keep:
            if (const auto* tab = confirming(m)) {
                const bool keep = t.hit == Hit::bar_close_keep;
                if (m.confirm_frame) {
                    fx.send(proto::CloseFrame{keep});
                    if (keep) toast(m, "frame closed · its shell runs on, hidden · " + prefix_label(m.prefix) + " b shows it", fx);
                } else {
                    const auto* w = my_window(m);
                    const bool can_keep = keep && w && w->tabs.size() > 1;
                    fx.send(proto::Close{tab->id, {}, can_keep});
                    if (can_keep)
                        toast(m, "closed " + tab->label + " · " + (tab->ends > 1 ? std::to_string(tab->ends) + " shells run" : std::string("its shell runs")) +
                                     " on, hidden · " + prefix_label(m.prefix) + " b shows it", fx);
                }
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
            if (m.pick_buffers) break;
            const auto r = resolve(m, t.index);
            if (r.shell || (r.tab && r.frame >= 0)) {  // a frame, a hidden shell: ask only if something running would end
                if (r.window->id != m.window) break;  // (another window's: from that window)
                const std::uint32_t id = shell_of(m, t.index);
                const auto policy = m.settings.confirm();
                const bool ends = r.shell || shell_views(m, id) <= 1;
                const bool ask = policy == "always" || (policy != "never" && ends && shell_running(m, id));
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
        case Hit::confirm_yes:
        case Hit::confirm_keep: {
            const int now_at = target_item(m);  // (rows may have moved since the ✕)
            if (now_at >= 0) close_item(m, now_at, fx, t.hit == Hit::confirm_keep);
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
        case Hit::native_setup: setup_native(m, fx); break;
        case Hit::btn_theme: open_themes(m, fx); break;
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
        case Hit::theme:  // a click in the gallery: that one, kept
            theme_select(m, t.index, fx);
            close_themes(m, true, fx);
            break;
        case Hit::btn_close: close_panel(m, fx); break;
        case Hit::search:
            if (m.mode != PanelMode::search) begin_search(m, fx);
            break;
        case Hit::found: run_found(m, t.index, fx); break;
        case Hit::buffer:
            close_panel(m, fx);
            fx.send(proto::ShowBuffer{static_cast<std::uint32_t>(t.index), 0});
            break;
        case Hit::card: open_item(m, t.index, fx); break;  // a tab of the window shown: go there
        case Hit::zoom_prev:
        case Hit::zoom_next:
            zoom_step(m, t.hit == Hit::zoom_prev ? -1 : 1);
            draw(m, fx);
            break;
        case Hit::zoom_to:
            if (m.selected == t.index) open_item(m, t.index, fx);  // the one shown: go there
            else m.selected = t.index, draw(m, fx);
            break;
        case Hit::preview:
            if (t.index < 0) {  // the stage with nothing selected on it: a click there is done
                close_panel(m, fx);
            } else if (m.pick_buffers && m.mode == PanelMode::search) {
                m.selected = t.index;
                draw(m, fx);  // clicking the live screen selects it; the preview is always visible
            } else if (m.staged) {
                open_item(m, t.index, fx);  // already at full size: activate the staged selection
            } else if (!m.zoom) {
                set_zoom(m, true, fx);  // a click on the inline preview takes the whole window
            } else {
                open_item(m, t.index, fx);  // and zoomed, a click goes there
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
std::string home_short(std::string p) {
    if (const char* h = std::getenv("HOME"); h && *h && p.starts_with(h)) p = "~" + p.substr(std::string_view(h).size());
    return p;
}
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

    if (m.pick_buffers) {
        // ⌃B b: this window's shells (a frame shows only its own window's):
        // hidden ones first, then the busiest; the one already here goes last
        struct B {
            std::uint32_t id;
            int tab;  // the tab that owns this shell (its number - 1), -1: none
            std::string label, home_label, cwd, program, title;
            std::uint8_t shown;
            bool running;
            std::int64_t active_ms, created_ms;
        };
        std::vector<B> bs;
        const proto::WindowInfo* w = my_window(m);
        if (w) {
            for (int k = 0; k < static_cast<int>(w->tabs.size()); ++k) {
                const auto& t = w->tabs[static_cast<std::size_t>(k)];
                if (t.panes <= 1 && (t.focus_shell == 0 || t.focus_shell == t.id))  // (the tab's entry is its one shell)
                    bs.push_back({t.id, k, t.label, t.label, t.cwd, t.program, t.title, std::max<std::uint8_t>(1, t.focus_views), t.running, t.active_ms, t.created_ms});
            }
            for (const auto& b : w->buffers) {
                int tab = -1;
                std::string home_label;
                for (int k = 0; k < static_cast<int>(w->tabs.size()); ++k)
                    if (w->tabs[static_cast<std::size_t>(k)].id == b.home) {
                        tab = k;
                        home_label = w->tabs[static_cast<std::size_t>(k)].label;
                    }
                bs.push_back({b.id, tab, b.label, std::move(home_label), b.cwd, b.program, b.title, b.shown, b.running, b.active_ms, b.created_ms});
            }
        }
        const proto::TabInfo* here = current_tab(m);
        const auto in_here = [&](const B& b) {
            return here && b.id == (here->focus_shell ? here->focus_shell : here->id);  // (the frame with the keys)
        };
        std::ranges::stable_sort(bs, [&](const B& a, const B& b) {
            const auto key = [&](const B& x) { return std::tuple{in_here(x), x.shown != 0, -x.active_ms}; };
            return key(a) < key(b);
        });
        for (const B& b : bs) {
            ui::Found f;
            f.kind = K::buffer;
            f.title = b.label;
            const bool here = in_here(b);
            f.shell.status = here ? "here" : b.shown == 0 ? "hidden"
                                                          : "shown in " + std::to_string(b.shown) + (b.shown == 1 ? " frame" : " frames");
            if (b.tab >= 0) {
                f.shell.home = "tab " + std::to_string(b.tab + 1);
                if (!b.home_label.empty() && b.home_label != b.label) f.shell.home += " · " + b.home_label;
            } else {
                f.shell.home = "no tab";
            }
            if (!b.title.empty() && b.title != b.label && b.title != b.program) f.shell.title = b.title;
            f.shell.process = b.running ? (b.program.empty() ? "running" : b.program) : "idle";
            f.shell.folder = b.cwd.empty() ? "unknown" : home_short(b.cwd);
            f.shell.created_ms = b.created_ms;
            std::string d;
            const auto add = [&](std::string s) {
                if (s.empty()) return;
                if (!d.empty()) d += " · ";
                d += std::move(s);
            };
            add("Status: " + f.shell.status);
            add("Home: " + f.shell.home);
            if (!f.shell.title.empty()) add("Title: " + f.shell.title);
            add((b.running ? "Running: " : "Process: ") + f.shell.process);
            add("Folder: " + f.shell.folder);
            f.glyph = b.running ? "●" : b.shown == 0 ? "○" : "◫";
            f.detail = std::move(d);
            f.target = {Hit::buffer, static_cast<int>(b.id)};
            best_of(std::move(f), {b.program, b.cwd, b.title});
        }
        if (!q.empty()) std::ranges::stable_sort(out, [](const ui::Found& a, const ui::Found& b) { return a.score > b.score; });
        if (out.size() > 200) {
            // The current shell is last by design; don't trim it off the picker.
            const int current = static_cast<int>(here_shell(m));
            const auto here = std::ranges::find_if(out, [&](const ui::Found& f) {
                return f.kind == K::buffer && f.target.index == current;
            });
            if (here != out.end() && here >= out.begin() + 200) out[199] = std::move(*here);
            out.resize(200);
        }
        m.found = std::move(out);
        return;
    }

    // tabs: this window's first, then the rest
    for (int pass = 0; pass < 2; ++pass)
        for (int i = 0; i < static_cast<int>(its.size()); ++i) {
            const auto& it = its[static_cast<std::size_t>(i)];
            if (it.machine >= 0) continue;
            const auto& w = m.windows.list[static_cast<std::size_t>(it.window)];
            if ((w.id == m.window) != (pass == 0) || !it.is_tab()) continue;
            const auto& t = w.tabs[static_cast<std::size_t>(it.tab)];
            ui::Found f;
            f.kind = K::tab;
            f.title = t.label;
            f.detail = (w.id == m.window ? std::string{} : w.name + " · ") + home_short(t.cwd);
            if (t.id == m.tab && w.id == m.window) f.detail = "here · " + f.detail;
            f.target = {Hit::row, i};
            f.item = i;
            best_of(std::move(f), {t.program, t.cwd, t.title, w.name});
        }
    for (int i = 0; i < static_cast<int>(its.size()); ++i) {
        const auto& it = its[static_cast<std::size_t>(i)];
        if (it.machine >= 0 && it.remote >= 0) {  // a window over there
            const Known& k = m.machines[static_cast<std::size_t>(it.machine)];
            const auto& rw = m.remote[k.host].windows[static_cast<std::size_t>(it.remote)];
            ui::Found f;
            f.kind = K::machine;
            f.title = rw.name;
            f.detail = "on " + k.host + " · " + std::to_string(rw.tabs) + (rw.tabs == 1 ? " tab" : " tabs");
            f.target = {Hit::row, i};
            f.item = i;
            std::string tabs;
            for (const auto& t : rw.tabs_text) tabs += t + " ";
            best_of(std::move(f), {k.host, tabs});
            continue;
        }
        if (it.machine >= 0) {  // a machine: by its name, or the window you used there
            const Known& k = m.machines[static_cast<std::size_t>(it.machine)];
            ui::Found f;
            f.kind = K::machine;
            f.title = k.host;
            f.detail = (k.window.empty() ? std::string{} : k.window + " · ") + ago_text(k.last_ms);
            f.target = {Hit::row, i};
            f.item = i;
            best_of(std::move(f), {k.window, "ssh"});
            continue;
        }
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
        if (its[static_cast<std::size_t>(i)].machine < 0 && its[static_cast<std::size_t>(i)].is_window() && m.windows.list[static_cast<std::size_t>(its[static_cast<std::size_t>(i)].window)].id == m.window)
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
    act("Rename this tab", "", {Hit::btn_rename, -1});
    if (here >= 0) act("Rename this window", m.window_name, {Hit::row_rename, here});
    act("Close this tab", "", key(A::kill));
    act("Split right", "a new frame beside this one", key(A::split_right));
    act("Split down", "a new frame below this one", key(A::split_down));
    if (m.split) act("Zoom this frame", "fill the tab with it; again: back", key(A::zoom_frame));
    act("Show a shell here", "any of this window's, in this frame", key(A::buffers));
    act("Next shell", "this frame shows the window's next shell", key(A::next_buffer));
    act("New shell here", "the current shell keeps running; ⌃B b can show it again", key(A::put_away));
    act("Detach", "leave; this window keeps running", {Hit::btn_detach, -1});
    act("Search this tab's history", "every match lit, n/N to jump", key(A::history));
    act("Keys & mouse", "what everything does", {Hit::btn_keys, -1});
    act("Settings", "colours, prefix, bar, mouse, …", {Hit::btn_settings, -1});
    if (m.native != Model::Native::none && m.kitty != Model::KittyRc::ok && m.settings.mouse())
        act("Set up native scrolling", "the wheel scrolls " + m.term_name + "'s own scrollback, clicks keep working", {Hit::native_setup, -1});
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
                f.detail = now ? "✓ now" : "setting";
                f.about = opts[o].help;
                f.target = {Hit::setting_choice, static_cast<int>(o) * ui::kChoiceStride + static_cast<int>(c)};
                best_of(std::move(f), {opts[o].key, opts[o].choices[c].value});
            }
    }

    std::ranges::stable_sort(out, [](const ui::Found& a, const ui::Found& b) { return a.score > b.score; });
    if (out.size() > 60) out.resize(60);
    m.found = std::move(out);
}

void begin_search(Model& m, Fx& fx) {
    m.mode = PanelMode::search;
    m.zoom = false;
    m.pick_buffers = false;
    m.input.clear();
    m.selected = m.scroll = 0;
    m.hover = {};
    draw(m, fx);
}

/// The pick list's first choice: a hidden shell, else the first row whose
/// shell isn't the one already here.
int pick_first(const Model& m) {
    const auto its = items(m);
    const std::uint32_t here = here_shell(m);
    for (int i = 0; i < static_cast<int>(its.size()); ++i)
        if (its[static_cast<std::size_t>(i)].is_shell()) return i;
    for (int i = 0; i < static_cast<int>(its.size()); ++i)
        if (const auto id = shell_of(m, i); id && id != here) return i;
    return its.size() > 1 ? 1 : 0;
}

/// ⌃B b: a quick picker -- this window's shells, one row each, flat (no
/// windows, no tabs: that's ⌃B s), the picked one live beside. ↵ shows it
/// in this frame, ⌃V beside it, ⌃S below; typing filters.
void begin_buffers(Model& m, Fx& fx) {
    m.mode = PanelMode::search;
    m.zoom = false;
    m.zoom_win = m.zoom_parent = -1;
    m.pick_buffers = true;
    m.input.clear();
    m.found.clear();
    m.hover = {};
    refresh_found(m);
    m.selected = 0;
    const int current = static_cast<int>(here_shell(m));
    for (int i = 0; i < static_cast<int>(m.found.size()); ++i)
        if (m.found[static_cast<std::size_t>(i)].target.index == current) {
            m.selected = i;
            break;
        }
    m.scroll = m.selected;
    draw(m, fx);
}

void end_search(Model& m, Fx& fx) {
    if (m.pick_buffers) return close_panel(m, fx);  // (the picker is all there is: esc is done)
    m.mode = PanelMode::list;
    m.pick_buffers = false;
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
        if (m.input.empty() || m.pick_buffers) return;
        // nothing matched: a new window called that
        const std::string name = m.input;
        close_panel(m, fx);
        fx.send(proto::NewWindow{name, "", m.settings.shell_command()});
        return;
    }
    const ui::Found f = m.found[static_cast<std::size_t>(i)];
    // leave search first, so actions that change the panel's mode win
    m.mode = PanelMode::list;
    m.pick_buffers = false;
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
    } else if (!k.ctrl && !k.alt && k.special == Special::none && k.cp >= 0x20 && s.size() < 64) {
        toe::term::append_utf8(s, k.cp);
    }
}

void panel_key(Model& m, const Key& k, Fx& fx) {
    const bool esc = k.special == Special::escape || (k.ctrl && (k.cp == U'c' || k.cp == U'g'));
    if (k.ctrl && k.cp == static_cast<char32_t>(m.prefix)) {
        // The prefix from the menu: the menu goes, and the next key is a command
        // (⌃B o from the map opens settings) -- not a letter typed at the shell.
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
        if (m.pick_buffers) {  // beside this frame: ⌃V right, ⌃S below (| and -, before you type)
            const bool right = (k.ctrl && k.cp == U'v') || (m.input.empty() && !k.ctrl && !k.alt && k.cp == U'|');
            const bool below = (k.ctrl && k.cp == U's') || (m.input.empty() && !k.ctrl && !k.alt && k.cp == U'-');
            if (right || below) {
                refresh_found(m);
                if (m.selected < 0 || m.selected >= nf) return;
                const ui::Found f = m.found[static_cast<std::size_t>(m.selected)];
                close_panel(m, fx);
                fx.send(proto::Split{below, {}, static_cast<std::uint32_t>(f.target.index)});
                return;
            }
        }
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

    if (m.mode == PanelMode::themes) {
        // the gallery: type to filter, ↑↓ tries each on (zero wears it at once), ↵ keeps, esc goes back
        m.hover = {};
        const int rows = theme_rows(m);
        if (esc) return close_themes(m, false, fx);
        if (k.special == Special::enter) return close_themes(m, true, fx);
        if (k.special == Special::up || k.special == Special::backtab || (k.ctrl && (k.cp == U'p' || k.cp == U'k'))) return theme_select(m, m.selected - 1, fx);
        if (k.special == Special::down || k.special == Special::tab || (k.ctrl && (k.cp == U'n' || k.cp == U'j'))) return theme_select(m, m.selected + 1, fx);
        if (k.special == Special::page_up) return theme_select(m, m.selected - rows, fx);
        if (k.special == Special::page_down) return theme_select(m, m.selected + rows, fx);
        if (k.special == Special::home) return theme_select(m, 0, fx);
        if (k.special == Special::end) return theme_select(m, static_cast<int>(m.theme_list.size()) - 1, fx);
        const std::string before = m.input;
        edit_line(m.input, k);
        if (m.input != before) {
            filter_themes(m);
            m.scroll = 0;
            return theme_select(m, 0, fx);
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
        if (k.cp == U'k' && !k.ctrl && !k.alt) return activate(m, {Hit::confirm_keep, m.target}, fx);
        return activate(m, {Hit::confirm_no, m.target}, fx);
    }
    if (m.zoom && m.mode == PanelMode::list && zoom_key(m, k, esc, fx)) return;
    if (k.ctrl && k.cp == U'z' && m.mode == PanelMode::list && !m.pick_buffers) return set_zoom(m, true, fx);
    if (k.cp == U' ' && m.mode == PanelMode::list && !k.ctrl && !k.alt) return;  // Space is not zoom
    if (esc) {
        if (m.mode == PanelMode::keys && !m.keys_direct) return activate(m, {Hit::btn_keys, -1}, fx);
        if (m.mode == PanelMode::settings && !m.keys_direct) return activate(m, {Hit::btn_settings, -1}, fx);
        return close_panel(m, fx);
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
        else if (k.cp == U's' && !k.ctrl && !k.alt) return setup_native(m, fx);  // the page's ✦ Set up button
        else if (k.cp == U'e' && !k.ctrl && !k.alt) return activate(m, {Hit::btn_edit_config, -1}, fx);
        else if ((k.special == Special::backspace || k.special == Special::del || k.cp == U'r') && m.settings.get(here) != 0)
            return change_setting(m, here, 0, fx);  // back to the default
        else if (here == Opt::theme && (k.special == Special::enter || k.cp == U' ')) return open_themes(m, fx);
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
    // ⌃V / ⌃S on a row of this window that has a shell: it, in a new frame beside / below this one
    if (k.ctrl && (k.cp == U'v' || k.cp == U's') && !m.zoom) {
        if (const std::uint32_t id = shell_of(m, m.selected)) {
            close_panel(m, fx);
            return fx.send(proto::Split{k.cp == U's', {}, id});
        }
        return draw(m, fx);
    }
    if (m.pick_buffers) {  // ⌃B b: ↑↓ over the rows with a shell, ↵ shows it here, typing filters
        if (esc) return close_panel(m, fx);
        const auto step = [&](int d) {
            for (int s = 1; s <= n; ++s) {
                const int i = ((m.selected + d * s) % n + n) % n;
                if (shell_of(m, i)) return void(m.selected = i);
            }
        };
        if (k.special == Special::up || k.special == Special::backtab || (k.ctrl && (k.cp == U'p' || k.cp == U'k'))) step(-1);
        else if (k.special == Special::down || k.special == Special::tab || (k.ctrl && (k.cp == U'n' || k.cp == U'j'))) step(1);
        else if (k.special == Special::home) m.selected = n - 1, step(1);
        else if (k.special == Special::end) m.selected = 0, step(-1);
        else if (k.special == Special::enter) return activate(m, {Hit::row, m.selected}, fx);
        else if (!k.ctrl && !k.alt && k.special == Special::none && k.cp > 0x20) {  // type to filter: the find view, only shells
            m.mode = PanelMode::search;
            m.input.clear();
            edit_line(m.input, k);
            m.selected = m.scroll = 0;
        }
        return draw(m, fx);
    }
    if (k.special == Special::up || k.special == Special::backtab || (k.ctrl && (k.cp == U'p' || k.cp == U'k')) || k.cp == U'k') {
        if (m.zoom) return step_tab(m, -1), draw(m, fx);
        m.selected = (m.selected + n) % (n + 1);
    } else if (k.special == Special::down || k.special == Special::tab || (k.ctrl && (k.cp == U'n' || k.cp == U'j')) || k.cp == U'j') {
        if (m.zoom) return step_tab(m, 1), draw(m, fx);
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

struct Mouse {
    int b = 0, x = 0, y = 0;  // SGR: button code, 1-based column and row
    bool release = false;
    bool handled = false;     // passive tracking (DECSET 2029): the terminal acted on it itself (a selection)
    [[nodiscard]] bool motion() const { return b & 32; }
    [[nodiscard]] bool wheel() const { return (b & 64) && !(b & 128); }
    [[nodiscard]] bool hwheel() const { return wheel() && (b & 2); }  // 66 left, 67 right
    [[nodiscard]] bool extra() const { return b & 128; }              // back / forward buttons
    [[nodiscard]] int button() const { return b & 3; }
    [[nodiscard]] bool shift() const { return b & 4; }
    [[nodiscard]] bool alt() const { return b & 8; }
    [[nodiscard]] bool ctrl() const { return b & 16; }
    [[nodiscard]] bool press() const { return !release && !motion() && !wheel() && !extra(); }
    /// Motion with no button held: whatever was pressed has been let go,
    /// whether or not its release reached us (outside the window, say).
    [[nodiscard]] bool buttons_up() const { return motion() && (b & 3) == 3; }
};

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
        if (in_panel && m.mode == PanelMode::themes) return theme_select(m, m.selected + ((ev.b & 1) ? 1 : -1), fx);
        if (in_panel && m.mode == PanelMode::list) {
            const int n = item_count(m);
            if (m.zoom && m.zoom_win >= 0) grid_step(m, (ev.b & 1) ? 1 : -1, 0);
            else if (m.zoom) zoom_step(m, (ev.b & 1) ? 1 : -1);
            else m.selected = std::clamp(m.selected + ((ev.b & 1) ? 1 : -1), 0, n);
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
    if (t.hit == Hit::row && m.zoom && m.mode == PanelMode::list)
        return activate(m, {Hit::zoom_to, t.index}, fx);  // first click previews; the selected row opens on the next
    if (t.hit == Hit::row) m.selected = t.index;  // one click opens: no double-click to learn
    activate(m, t, fx);
}

void live_input(Model& m, std::string_view in, Fx& fx);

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

void panel_input(Model& m, std::string_view in, Fx& fx) {
    std::string buf = std::exchange(m.key_rest, {});
    buf.append(in);
    std::string_view s = buf;
    std::size_t i = 0;
    while (i < s.size()) {
        auto ms = s.find("\x1b[<", i);
        const auto cs = s.find("\x1b[M", i);  // the classic encoding (no SGR here)
        const bool classic = cs != s.npos && cs < ms;
        if (classic) ms = cs;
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
                    // The menu closed on this key (⌃B: the next key is a
                    // command; ↵ opened something): what came after it in the
                    // same read is live input -- ⌃B o pressed fast is one read.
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
        case A::split_right:
        case A::split_down:
            close_panel(m, fx);
            fx.send(proto::Split{a == A::split_down, {}, 0});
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
        case A::buffers:
            open_panel(m, fx, PanelMode::list, true);
            begin_buffers(m, fx);
            break;
        case A::next_buffer:
        case A::prev_buffer:
            close_panel(m, fx);
            fx.send(proto::ShowBuffer{0, static_cast<std::int8_t>(a == A::next_buffer ? 1 : -1)});
            break;
        case A::put_away:
            close_panel(m, fx);
            fx.send(proto::PutAway{m.settings.shell_command()});
            break;
        case A::kill: {
            if (m.split) {  // split: just this frame
                const proto::TabInfo* tab = nullptr;
                if (const auto* w = my_window(m))
                    for (const auto& x : w->tabs)
                        if (x.id == m.tab) tab = &x;
                const auto policy = m.settings.confirm();
                if (tab && tab->focus_views > 1) {
                    std::string where = "in another tab";
                    if (const auto* w = my_window(m))
                        for (std::size_t i = 0; i < w->tabs.size(); ++i)
                            if (w->tabs[i].id != tab->id && w->tabs[i].focus_shell == tab->focus_shell) where = "in tab " + std::to_string(i + 1);
                    if (where == "in another tab" && tab->panes > 1) where = "in this tab";
                    toast(m, "frame closed · its shell still shown " + where, fx);
                    fx.send(proto::CloseFrame{});
                    break;
                }
                const bool busy = tab && tab_is_busy(*tab);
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
        case A::find:
            open_panel(m, fx);
            begin_search(m, fx);
            break;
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
//     it again on the next keystroke or after a few quiet seconds;
//   - on the alternate screen (less, man) the wheel becomes arrow keys, the
//     way terminals do it for programs that don't use the mouse.

// How long the terminal keeps the mouse after the wheel lends it: zero can't
// see the wheel (or a click) meanwhile, so it takes it back soon -- a click
// a moment after you stop scrolling is zero's again. A wheel turned right
// after it came back means you were still scrolling: the next lend is longer.
constexpr int kLendFirst = 900, kLendMax = 6000, kStillScrolling = 900;

std::int64_t steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void lend_mouse(Model& m, Fx& fx);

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
/// What leaving (detach, zero ssh, a lost server) puts on the terminal
/// before it's given back.
std::string goodbye(Model& m) {
    std::string out = unlink(m) + clear_selection(m) + reset_pointer(m);
    return out + m.outer.detach();
}

/// Output went by under a selection: follow it up the screen as the rows
/// scrolled, and paint it again -- unless its text changed (or left the
/// screen), which ends it, as in any terminal.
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
    if (m.sel.r0 < 0 || m.sel.r1 > sel_last_row(m) || m.outer.selection_text(m.sel) != m.sel_text) {
        m.selected_any = m.selecting = false;  // (its rows were given back before the output)
        m.sel_text.clear();
        return;
    }
    fx.out += m.outer.ui_begin() + m.outer.paint_selection(m.sel) + m.outer.ui_end();
}

// ── the terminal's own scrollback, scrolled by zero ──────────────────────────────────
//
// No terminal lets a program take clicks but leave it the wheel: mouse
// reporting is all or nothing (kitty, Ghostty, VTE and xterm all swallow
// the wheel in every mouse mode, X10 included). Two terminals can be told
// in band to scroll their own view, though, so zero keeps the mouse and
// says "up 3" per wheel tick -- the terminal's real scrollback moves, and a
// click (or a key: they do that themselves) brings it back to the bottom:
//  - kitty: remote control, DCS @kitty-cmd scroll-window. kitty.conf grants
//    that one command: remote_control_password "" scroll-window
//  - WezTerm: a user var (OSC 1337 SetUserVar) its config acts on, from a
//    few lines of wezterm.lua (native_setup() below)
// zero asks once at attach; elsewhere -- or before it's set up -- it lends
// the terminal the mouse for the wheel, and takes it back a moment later.

std::string kitty_cmd(std::string_view payload, bool reply) {
    std::string s = "\x1bP@kitty-cmd{\"cmd\":\"scroll-window\",\"version\":[0,14,2],";
    if (!reply) s += "\"no_response\":true,";
    s += "\"payload\":{\"amount\":";
    s += payload;
    s += "}}\x1b\\";
    return s;
}

std::string base64(std::string_view in) {
    static constexpr char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    std::size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        const unsigned v = (static_cast<unsigned char>(in[i]) << 16) | (static_cast<unsigned char>(in[i + 1]) << 8) | static_cast<unsigned char>(in[i + 2]);
        out += {tbl[v >> 18], tbl[(v >> 12) & 63], tbl[(v >> 6) & 63], tbl[v & 63]};
    }
    if (i + 1 == in.size()) {
        const unsigned v = static_cast<unsigned char>(in[i]) << 16;
        out += {tbl[v >> 18], tbl[(v >> 12) & 63], '=', '='};
    } else if (i + 2 == in.size()) {
        const unsigned v = (static_cast<unsigned char>(in[i]) << 16) | (static_cast<unsigned char>(in[i + 1]) << 8);
        out += {tbl[v >> 18], tbl[(v >> 12) & 63], tbl[(v >> 6) & 63], '='};
    }
    return out;
}

/// WezTerm: set the zero_scroll user var (`what`: a line count, "end" or "?").
/// A sequence number keeps each one a change, which is all WezTerm acts on.
std::string wez_cmd(Model& m, std::string_view what) {
    return "\x1b]1337;SetUserVar=zero_scroll=" + base64(std::string(what) + " " + std::to_string(++m.native_seq)) + "\a";
}

/// The request that moves the terminal's view by dy rows (up: dy < 0), or to the bottom.
std::string native_cmd(Model& m, int dy, bool bottom) {
    if (m.native == Model::Native::wezterm) return wez_cmd(m, bottom ? "end" : std::to_string(dy));
    return kitty_cmd(bottom ? "[\"end\",null]" : "[" + std::to_string(dy) + ",\"l\"]", false);
}

/// The terminal's view up (dy < 0) or down by |dy| rows; to the bottom when it gets there.
void native_scroll(Model& m, int dy, Fx& fx) {
    if (dy > 0 && m.native_up <= 0) return;  // live already
    m.native_up = std::max(0, m.native_up - dy);
    fx.out += native_cmd(m, dy, m.native_up == 0);  // (exactly the bottom when it gets there: the count may be off)
    fx.out += unlink(m) + clear_selection(m);  // (their rows aren't where the pointer sees them now)
}

/// Back to live: the terminal's view to the bottom.
void native_live(Model& m, Fx& fx) {
    if (m.native_up <= 0) return;
    m.native_up = 0;
    fx.out += native_cmd(m, 0, true);
}

/// Ask the terminal whether it scrolls for us (its answer: native_replies).
std::string native_probe(Model& m) {
    if (m.native == Model::Native::wezterm) return wez_cmd(m, "?");
    return kitty_cmd("[0,\"l\"]", true);  // (scrolls nothing; the answer says yes or no)
}

}  // namespace

/// What the terminal needs to scroll for zero: kitty.conf's line, or the
/// lines for wezterm.lua (empty: nothing can be set up there).
std::string native_setup(std::string_view term) {
    if (term == "kitty") return "remote_control_password \"\" scroll-window\n";
    if (term == "WezTerm")
        return "-- zero: the wheel scrolls WezTerm's own scrollback, clicks keep working\n"
               "wezterm.on('user-var-changed', function(window, pane, name, value)\n"
               "  if name ~= 'zero_scroll' then return end\n"
               "  local what = value:match('^(%S+)')\n"
               "  if what == '?' then pane:send_text('\\x1bP@zero-scroll ok\\x1b\\\\')\n"
               "  elseif what == 'end' then window:perform_action(wezterm.action.ScrollToBottom, pane)\n"
               "  elseif tonumber(what) then window:perform_action(wezterm.action.ScrollByLine(tonumber(what)), pane) end\n"
               "end)\n";
    return {};
}

namespace {

/// The terminal's config file here (kitty.conf, wezterm.lua), or "".
std::string terminal_config(std::string_view term) {
    // (kitty and WezTerm read ~/.config on every OS, Windows included,
    // unless XDG_CONFIG_HOME says otherwise)
    const char* x = std::getenv("XDG_CONFIG_HOME");
    const std::string& h = paths::home();
    const std::string cfg = x && *x ? std::string(x) : !h.empty() ? sys::join(h, ".config") : std::string{};
    if (cfg.empty()) return {};
    if (term == "kitty") return sys::join(sys::join(cfg, "kitty"), "kitty.conf");
    if (term == "WezTerm") {
        if (const std::string dot = sys::join(h, ".wezterm.lua"); !h.empty() && maya::platform::path_exists(dot)) return dot;
        return sys::join(sys::join(cfg, "wezterm"), "wezterm.lua");
    }
    return {};
}

/// ✦ Set up native scrolling. Here (not over ssh: that config is on your
/// own machine): zero's lines go into the terminal's config -- once, with a
/// copy of the file kept as .zero-backup -- and zero asks the terminal again.
/// Over ssh, or where the file can't be written: the lines go on the
/// clipboard, with where to put them.
void setup_native(Model& m, Fx& fx) {
    const std::string lines = native_setup(m.term_name);
    if (lines.empty()) return toast(m, m.term_name.empty() ? "this terminal can't be scrolled for zero" : m.term_name + " can't be scrolled for zero", fx);
    const std::string path = terminal_config(m.term_name);
    const bool remote = std::getenv("SSH_CONNECTION") != nullptr;
    std::string text;
    if (!remote && !path.empty()) {
        std::ifstream in(path);
        std::ostringstream s;
        s << in.rdbuf();
        text = s.str();
    }
    const bool wez = m.term_name == "WezTerm";
    if (!remote && !path.empty() && (!wez || text.find("return") != std::string::npos || text.empty())) {
        if (text.find("zero_scroll") == std::string::npos && text.find("scroll-window") == std::string::npos) {
            std::ofstream(path + ".zero-backup") << text;
            if (wez) {
                // before the config's final `return`: wezterm.on must run when the file loads
                std::string add = text.find("require 'wezterm'") == std::string::npos && text.find("require \"wezterm\"") == std::string::npos
                                      ? "local wezterm = require 'wezterm'\n" + lines
                                      : lines;
                const auto ret = text.rfind("\nreturn");
                if (text.empty()) text = add + "return {}\n";
                else if (ret != std::string::npos) text.insert(ret + 1, add + "\n");
                else text += "\n" + add;
            } else {
                text += (text.empty() || text.back() == '\n' ? "" : "\n") + std::string("\n# zero: the wheel scrolls kitty's own scrollback, clicks keep working\n") + lines;
            }
            maya::platform::make_parent_dirs(path);
            std::ofstream out(path, std::ios::trunc);
            if (out << text) {
                toast(m, wez ? "wezterm.lua: added zero's lines · WezTerm reloads it by itself" : "kitty.conf: added zero's line · reload kitty (⌃⇧F5)", fx);
                m.kitty = Model::KittyRc::asking;  // ask again once it's read (the next attach, or now: WezTerm)
                m.kitty_sent = false;
                if (wez) {
                    m.kitty_sent = true;
                    fx.out += native_probe(m);
                    fx.cmds.push_back(Cmd::after("native-probe", std::chrono::milliseconds(3000), Pulse{0, false, false, true}));
                }
                if (m.open) draw(m, fx);
                return;
            }
        } else {
            toast(m, wez ? "wezterm.lua has zero's lines already · is it the one loaded?" : "kitty.conf has zero's line already · reload kitty (⌃⇧F5)", fx);
            return;
        }
    }
    copy(m, lines, fx);
    toast(m, "copied: paste it into " + (wez ? std::string("wezterm.lua") : std::string("kitty.conf")) + " on your own machine", fx);
}

/// The terminal's answers to zero: taken out of the input (never the
/// program's), and the probe's answer remembered. kitty answers every
/// probe, yes or no; WezTerm only when its config has zero's lines.
void kitty_replies(Model& m, std::string& in) {
    if (m.kitty == Model::KittyRc::none && m.kitty_rest.empty()) return;
    in.insert(0, std::exchange(m.kitty_rest, {}));
    static constexpr std::string_view heads[] = {"\x1bP@kitty-cmd", "\x1bP@zero-scroll"};
    for (;;) {
        std::size_t at = std::string::npos;
        std::string_view head;
        for (const auto h : heads)
            if (const auto a = in.find(h); a < at) at = a, head = h;
        if (at == std::string::npos) break;
        const auto end = in.find("\x1b\\", at);
        if (end == std::string::npos) {  // the rest is on its way
            if (in.size() - at < 4096) m.kitty_rest = in.substr(at);
            in.resize(at);
            return;
        }
        const std::string_view body = std::string_view(in).substr(at + head.size(), end - at - head.size());
        if (m.kitty == Model::KittyRc::asking)
            m.kitty = body.find("\"ok\": true") != body.npos || body.find("\"ok\":true") != body.npos || body.starts_with(" ok")
                          ? Model::KittyRc::ok
                          : Model::KittyRc::no;
        in.erase(at, end + 2 - at);
    }
    // a reply's first bytes at the very end of a read (only the probe is answered: only then)
    if (m.kitty != Model::KittyRc::asking) return;
    for (const auto head : heads)
        for (std::size_t k = std::min(in.size(), head.size() - 1); k >= 2; --k)
            if (std::string_view(in).ends_with(head.substr(0, k))) {
                m.kitty_rest = in.substr(in.size() - k);
                in.resize(in.size() - k);
                return;
            }
}

void lend_mouse(Model& m, Fx& fx) {
    m.lent = true;
    fx.out += unlink(m) + reset_pointer(m);
    fx.out += m.outer.set_capture(false);
    fx.out += "\x1b[?1004h";  // focus reports: a click back into this window takes the mouse back (zero filters them)
    ++m.lend_gen;
    // Still scrolling? (a tick within moments of the timer taking it back)
    const bool still = m.lend_timed_out && m.lend_back_ms > 0 && steady_ms() - m.lend_back_ms < kStillScrolling;
    if (still) {
        // the first lend was too short for how you scroll: next time, longer
        if (++m.gesture_lends == 1) m.first_lend_ms = std::min(m.first_lend_ms * 3 / 2, 2500);
        m.lend_ms = std::min(std::max(m.lend_ms, m.first_lend_ms) * 2, kLendMax);
    } else {
        // a new gesture; the last one ended within its first lend: that can be shorter
        if (m.gesture_lends == 0 && m.lend_timed_out) m.first_lend_ms = std::max(m.first_lend_ms * 7 / 8, 500);
        m.gesture_lends = 0;
        m.lend_ms = m.first_lend_ms;
    }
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
// terminal's own scrollback anyway:
//   - kitty / WezTerm, set up: zero scrolls their view in place and keeps
//     the mouse (clicks work while scrolled);
//   - everywhere else: the first tick lends the mouse to the terminal, so
//     its own scrollback scrolls natively; a key, a click back into the
//     window (focus) or a pause in the scrolling takes it back.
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
    // the history, a zoom): no passive hold then. Nor while a tab is dragged:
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
    return m.outer.bar_floating() ? m.outer.bar_row() - 1 : m.outer.program_size().rows - 1;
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
    copy(m, text, fx);  // (a middle click pastes it)
    const auto n = text.size();
    toast(m, "copied " + std::to_string(n) + (n == 1 ? " char" : " chars") + (m.sel.block ? " · block" : ""), fx);
}

/// A link, opened: by the desktop here -- or, in a session over ssh where
/// there's no desktop to ask, copied for you to open.
void open_link(Model& m, const std::string& url, Fx& fx) {
    static constexpr std::string_view safe[] = {"http://", "https://", "file://", "mailto:", "ftp://"};
    if (std::ranges::none_of(safe, [&](std::string_view s) { return url.starts_with(s); })) {
        copy(m, url, fx);
        return toast(m, "copied the link (not opening " + url.substr(0, url.find(':')) + ": links)", fx);
    }
    if (std::getenv("SSH_CONNECTION") && !std::getenv("ZERO_OPENER")) {
        copy(m, url, fx);
        return toast(m, "copied the link (this machine has no browser here)", fx);
    }
    fx.cmds.emplace_back(OpenUrl{url});
    toast(m, "opening " + url, fx);
}

/// Middle click: paste what zero last copied, as the terminal would paste it.
void paste_clip(const Model& m, std::string& out) {
    if (m.clip.empty()) return;
    std::string t = m.clip;
    for (std::size_t p; (p = t.find("\x1b[201~")) != std::string::npos;) t.erase(p, 6);  // (it can't end the paste early)
    if (m.outer.screen().bracketed_paste()) {
        out += "\x1b[200~" + t + "\x1b[201~";
    } else {
        std::ranges::replace(t, '\n', '\r');  // as a terminal pastes: Enter, not line feed
        out += t;
    }
}

// ── fullscreen scrolling ──────────────────────────────────────────────────
//
// On the alternate screen the terminal has no scrollback, which is why
// scrolling in tmux means a "copy mode". zero's server has every tab's
// history, so the wheel (or Shift+PgUp) just shows it: rows painted over
// the program's, a pill saying how far up you are, live output held back
// meanwhile. Wheel down to the bottom, esc, or simply typing: back to live.
// Shift+drag selects it, as the terminal always does.

void end_scroll(Model& m, Fx& fx) {
    if (!m.history) return;
    m.history = false;
    m.history_in_frame = false;
    m.history_x = m.history_y = m.history_w = m.history_h = 0;
    m.hview.reset();
    m.hist_cv = {};
    m.hselecting = m.hselected = false;
    m.hlink.reset();
    m.hkeys = false;
    m.hist_pushed = 0;
    m.hist_inflight = m.hist_stale = false;
    m.scroll_off = 0;
    m.find.clear();
    m.find_typing = false;
    m.find_at = -1;
    fx.out += m.outer.ui_begin() + m.outer.restore_rows(0, m.outer.program_size().rows - 1) + m.outer.ui_end();
    if (!m.held_output.empty() && !m.open) {
        fx.out += m.outer.program(m.held_output);
        m.held_output.clear();
    }
    draw_bar(m, fx);
}

std::uint16_t view_rows(const Model& m) {
    if (m.split && m.history_in_frame && m.history_h > 0) return static_cast<std::uint16_t>(m.history_h);
    return static_cast<std::uint16_t>(m.outer.program_size().rows);
}

/// Ask for the view again (at the current place, with the search lit).
void refresh_history(Model& m, Fx& fx) {
    m.hist_inflight = true;
    m.hist_stale = false;
    fx.send(proto::Scroll{m.scroll_off, view_rows(m), m.find, 0, m.find_at, m.hist_pushed});
}
void scroll_by(Model& m, int delta, Fx& fx);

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
            const auto b = static_cast<unsigned char>(run.text[i]);
            std::size_t n = b < 0x80 ? 1 : b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : b >= 0xC0 ? 2 : 1;
            n = std::min(n, run.text.size() - i);
            const std::string g = run.text.substr(i, n);
            i += n;
            const int w = ui::text_width(g);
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
                                   m.settings.accent(), m.find, m.find_typing, mark, !m.held_output.empty());
        } else {
            cv = ui::history(*m.hview, W, H, m.settings.accent(), m.find, m.find_typing, mark, !m.held_output.empty());
        }
    } else {
        cv = ui::history(*m.hview, W, H, m.settings.accent(), m.find, m.find_typing, mark, !m.held_output.empty());
    }
    fx.out += m.outer.ui_begin() + (whole ? cv.render(0) : cv.render_diff(m.hist_cv, 0)) + m.outer.ui_end() + "\x1b[?25l";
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
        copy(m, text, fx);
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
        std::string out;
        paste_clip(m, out);
        if (out.empty()) return;
        end_scroll(m, fx);
        return fx.send(proto::Input{std::move(out)});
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
    const int want = std::max(0, m.scroll_off + delta);
    if (!m.history) fx.out += m.outer.adopt();  // (zero's view takes every row: the terminal's go up, kept)
    if (m.history && m.scroll_total > 0 && want > m.scroll_total && m.scroll_off == m.scroll_total) return;
    if (want == 0 && m.find.empty() && !m.find_typing) return end_scroll(m, fx);  // the bottom: live again
    m.history = true;
    m.scroll_off = m.scroll_total > 0 ? std::min(want, m.scroll_total) : want;
    refresh_history(m, fx);
    draw_bar(m, fx);  // (inline: it goes to the last row while the history covers the rest)
}

/// Jump to the next match: older (+1) or newer (-1) than the one we're on;
/// from the bottom when there isn't one yet (search as you type).
void find_next(Model& m, int dir, Fx& fx) {
    if (m.find.empty()) return;
    m.hist_inflight = true;
    m.hist_stale = false;
    fx.send(proto::Scroll{m.scroll_off, view_rows(m), m.find, static_cast<std::int8_t>(dir), m.find_typing ? -1 : m.find_at, m.hist_pushed});
}

/// ⌃B h (or / while scrolled): search the tab's history.
void begin_find(Model& m, Fx& fx) {
    if (!m.history) fx.out += m.outer.adopt();
    m.history = true;
    m.find_typing = true;
    m.find.clear();
    m.find_at = -1;
    refresh_history(m, fx);
    draw_bar(m, fx);
}

/// Input while the history is shown: ↑↓ PgUp PgDn g G and the wheel move;
/// / searches, n/N jump; esc / q go back; anything else goes back AND goes
/// to the program.
void hist_mouse(Model& m, const Mouse& ev, Fx& fx);
void draw_history(Model& m, Fx& fx, bool whole);
std::string hv_text(const Model& m, Outer::Span s);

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
    const int W = m.outer.full().cols, H = m.outer.program_size().rows, off = m.hview->offset;
    if (m.hkeys) {
        if (r == "\x1b" || r.starts_with("\r") || r.starts_with("y")) {
            i += 1;
            if (r != "\x1b") {
                const std::string text = hv_text(m, m.hsel);
                if (!text.empty()) {
                    copy(m, text, fx);
                    toast(m, "copied " + std::to_string(text.size()) + (text.size() == 1 ? " char" : " chars"), fx);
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
    const int page = std::max(1, m.outer.program_size().rows - 2);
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
                    end_scroll(m, fx);  // the bar: back to live, then it's a click like any other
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
        end_scroll(m, fx);  // typing: live again, and the key goes on
        rest.assign(r);
        return;
    }
}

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
    // below an inline bar, over kitty's history, mid-selection. (Over the bar
    // it flips tabs instead, and Cycle counts as use itself.)
    if (ev.wheel() && y0 != m.outer.bar_row()) fx.send(proto::Use{});

    // kitty's view scrolled back: the pointer is over history, not the live
    // screen. A press (any button) brings it back to live -- as typing does --
    // and is spent on that; motion means nothing until then.
    if (m.native_swallow && (ev.release || ev.buttons_up())) {
        m.native_swallow = false;
        return;
    }
    if (m.native_up > 0 && !ev.wheel()) {
        if (ev.press() || ev.extra()) {
            native_live(m, fx);
            m.native_swallow = !ev.extra();
        }
        return;
    }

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
        } else if (m.kitty == Model::KittyRc::ok && !m.settings.wheel_zero()) {
            native_scroll(m, (ev.b & 1) ? 3 : -3, fx);  // the terminal's own scrollback; zero keeps the mouse
        } else {
            if (m.native != Model::Native::none && m.kitty == Model::KittyRc::asking && !m.kitty_sent) {
                m.kitty_sent = true;  // set up meanwhile (kitty reloaded): ask again, for the next tick
                fx.out += native_probe(m);
            }
            // it said no, a while ago: ask again (kitty.conf may have been reloaded since)
            if (m.native != Model::Native::none && m.kitty == Model::KittyRc::no && steady_ms() - m.native_asked_ms > 5000) {
                m.native_asked_ms = steady_ms();
                m.kitty = Model::KittyRc::asking;
                m.kitty_sent = true;
                fx.out += native_probe(m);
                if (m.native == Model::Native::wezterm)
                    fx.cmds.push_back(Cmd::after("native-probe", std::chrono::milliseconds(1500), Pulse{0, false, false, true}));
            }
            if (m.native != Model::Native::none && m.kitty != Model::KittyRc::ok && !m.kitty_hint && m.native_asked_ms &&
                m.settings.mouse()) {
                m.kitty_hint = true;
                toast(m, "◆ Settings › Set up native scrolling: clicks keep working while scrolled", fx);
            }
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
    if (ev.motion()) {  // the pointer over text: a link under it lights up
        auto link = m.outer.link_at(y0, x0);
        set_pointer(m, link ? "pointer" : "text", fx);
        return hover_link(m, std::move(link), fx);
    }
    if (ev.release) return;
    if (ev.button() == 2) return open_panel(m, fx);  // right click: the menu
    if (ev.button() == 1) return paste_clip(m, out);  // middle click: paste what zero copied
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
        // typing: the mouse comes back to zero, a selection goes away (and kitty's
        // view comes to the bottom by itself, as on any key)
        take_mouse(m, fx);
        fx.out += clear_selection(m);
        m.native_up = 0;
    };
    while (i < in.size()) {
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
            const auto* cw = my_window(m);
            const bool keep = !k.ctrl && !k.alt && (k.cp == U'k' || k.cp == U'K') && (m.confirm_frame || (cw && cw->tabs.size() > 1));
            if (yes || no || keep) {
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
                activate(m, {keep ? Hit::bar_close_keep : yes ? Hit::bar_close_yes : Hit::bar_close_no, -1}, fx);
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
            if (m.picking_frame) {  // ⌃B w, then: press the frame's label; anything else (esc too): never mind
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
                if (k.shift) {  // ⌃B Shift+arrow: move the border; more Shift+arrows keep going
                    fx.send(proto::ResizeFrame{dir});
                    m.resize_until = m.now_ms + 800;
                } else {        // ⌃B arrow: the next pane that way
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
            if (m.history) {  // ⌃B h: what follows is the search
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
                    m.late_cpr_until = 0;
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
        // A read can end in the middle of an escape sequence (⌃B from kitty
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
                // A zero runs in this tab (zero ssh box): the prefix is its.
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

constexpr auto kReplyWait = std::chrono::milliseconds(300);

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
        const std::size_t n = maya::replies::reply_length(rest);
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
    for (std::size_t r = g.find('\x1b'); r != g.npos; r = g.find('\x1b', r + 1)) {
        const std::size_t n = maya::replies::reply_length(std::string_view(g).substr(r), true);
        if (n && n != maya::replies::kNotAReply && maya::replies::decode(std::string_view(g).substr(r, n)).kind == maya::replies::Reply::Kind::cursor)
            return true;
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
    int passive = 0, sgr = -1, row = -1;
    for (std::size_t i = 0; i < got.size();) {
        const std::size_t n = got[i] == '\x1b' ? maya::replies::reply_length(std::string_view(got).substr(i), row < 0) : maya::replies::kNotAReply;
        if (n == 0 || n == maya::replies::kNotAReply) {
            g += got[i++];
            continue;
        }
        using K = maya::replies::Reply::Kind;
        const auto said = maya::replies::decode(std::string_view(got).substr(i, n));
        if (said.kind == K::version) version = said.version;
        if (said.kind == K::mode && said.mode == 2029) passive = said.mode_value == 1 || said.mode_value == 2 ? said.mode_value : 0;
        if (said.kind == K::mode && said.mode == 1006) sgr = said.mode_value;
        if (said.kind == K::cursor) {
            row = said.row;
            m.late_cpr_until = 0;
        }
        if (said.kind == K::other) g.append(got, i, n);  // (someone else's answer: strip_replies below)
        i += n;
    }
    const proto::Size full = a.full;
    const bool fs = m.settings.fullscreen();
    int cursor = row > 0 ? std::clamp(row - 1, 0, full.rows - 1) : full.rows - 1;
    // Back after an upgrade: the screen is as it was -- nothing may scroll it
    // (the cursor is on the program's rows, above the bar, as zero left it).
    if (m.resume) cursor = std::min(cursor, full.rows - 2);
    std::string setup = m.outer.attach(full, cursor, fs, m.resume);
    // The mouse, as this terminal can do it best (docs/inline-mouse.md)
    const char* term_env = std::getenv("TERM");
    const bool console = term_env && (std::string_view(term_env) == "linux" || std::string_view(term_env).starts_with("linux-"));
    m.outer.set_mouse_protocol(passive != 0 && !std::getenv("ZERO_NO_PASSIVE_MOUSE"), console || sgr == 0);
    // inline: the rows above the cursor are the terminal's (your prompt, what
    // ran before). zero leaves them be; output pushes them up.
    if (!fs) m.outer.set_foreign(m.resume ? std::min(m.resume_keep, full.rows - 1) : m.outer.screen().cursor().row.get());
    // Which terminal: what the environment says (it names the terminal around
    // us -- over ssh, TERM and LC_TERMINAL travel), else what it said (XTVERSION).
    m.term_name = version.substr(0, version.find_first_of(" ("));
    {
        const std::string term = a.hello.term;
        const char* tp = std::getenv("TERM_PROGRAM");
        std::string env_name;
        if (term == "xterm-kitty" || std::getenv("KITTY_WINDOW_ID")) env_name = "kitty";
        else if (std::getenv("WEZTERM_PANE") || (tp && std::string_view(tp) == "WezTerm")) env_name = "WezTerm";
        else if (tp && *tp && std::string_view(tp) != "tmux" && std::string_view(tp) != "zero") env_name = tp;
        else if (term.starts_with("foot")) env_name = "foot";
        else if (std::getenv("VTE_VERSION")) env_name = "VTE";
        if (!env_name.empty()) m.term_name = env_name;
        if (m.term_name == "xterm-kitty" || m.term_name.starts_with("kitty")) m.term_name = "kitty";
        if (m.term_name.starts_with("WezTerm") || m.term_name.starts_with("wezterm")) m.term_name = "WezTerm";
    }
    // kitty and WezTerm scroll their own view for us when set up: ask once (Attached sends it)
    if (m.term_name == "kitty") m.native = Model::Native::kitty;
    if (m.term_name == "WezTerm") m.native = Model::Native::wezterm;
    if (m.native != Model::Native::none) m.kitty = Model::KittyRc::asking;
    setup += "\x1b]7777;zero;on\x1b\\";  // a zero outside us (we're in one of its tabs, over ssh): steps aside
    m.outer.set_pinned(m.settings.pinned());
    if (m.settings.mouse()) setup += m.outer.set_capture(true);  // the bar is clickable from the start
    // focus reports, always: coming back to this terminal makes it the one in
    // use (another on the same window may have the tab's size). zero filters them.
    setup += "\x1b[?1004h";
    fx.out += setup;
    // (what came with the answers: a late reply from whoever ran here before
    // zero isn't typing either)
    strip_replies(m, g, fx);
    m.reply_hold.clear();
    m.key_rest = std::exchange(m.typed_hold, {}) + std::move(g);  // typed while we connected (or while the zero before restarted): it goes first, once the window is there (Attached)
    // the window, sized for what's left above the bar
    a.hello.size = m.outer.program_size();
    a.hello.cursor_row = fs ? -1 : m.outer.screen().cursor().row.get();
    if (m.resume) {
        a.hello.resume = true;
        a.hello.keep_rows = m.resume_keep;
        a.hello.in_use = m.resume_in_use;
    }
    fx.send(std::move(a.hello));
    fx.send(look(m));
    fx.send(proto::List{});
    fx.cmds.push_back(Cmd::cancel("probe-end"));
}

/// Program output, live: pass it through the outer terminal, redraw the bar
/// if the program wrote over it.
void program_output(Model& m, std::string_view bytes, Fx& fx) {
    // kitty's view scrolled back: it stays on its text as lines scroll into
    // history (kitty bumps it), and goes live on a screen switch or a cleared
    // scrollback -- zero's count follows suit
    struct NativeTrack {
        Model& m;
        std::uint64_t pushed;
        bool alt;
        ~NativeTrack() {
            if (m.native_up <= 0) return;
            if (m.outer.screen().on_alt_screen() != alt) m.native_up = 0;
            else m.native_up += static_cast<int>(std::min<std::uint64_t>(m.outer.pushed_rows() - pushed, 1u << 20));
        }
    } track{m, m.outer.pushed_rows(), m.outer.screen().on_alt_screen()};
    if (m.native_up > 0 && bytes.find("\x1b[3J") != std::string_view::npos) m.native_up = 0;
    // Mid-frame (the program began a synchronized update and hasn't ended
    // it): let it finish, or the terminal would sit frozen behind the menu.
    if ((m.open || m.history) && m.outer.screen().sync_active() && !m.outer.covered()) {
        fx.out += m.outer.program(bytes);
        if (!m.outer.screen().sync_active()) {  // done: the menu goes back on top
            if (m.open) draw(m, fx);
        }
        return;
    }
    if (m.open || m.history) {  // the program's rows are covered: keep it for later
        const bool first = m.held_output.empty();
        m.held_output.append(bytes);
        if (m.history && !m.open) {  // the view stays on what you read; what's new flows in below it
            if (first) draw_history(m, fx, false);  // "● new output ↓"
            if (m.hist_inflight) m.hist_stale = true;
            else refresh_history(m, fx);
        }
        if (m.held_output.size() > kMaxHeld) {  // don't sit on megabytes: back to live
            close_panel(m, fx);
            end_scroll(m, fx);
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

}  // namespace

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

Cmd Client::update(Model& m, Stdin s) {
    sys::lat("c.key");
    m.now_ms = s.now_ms;
    Fx fx;
    if (!m.restarting.empty()) {  // the server's restarting: the new zero here takes these
        m.typed_hold += s.bytes;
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
    kitty_replies(m, s.bytes);
    if (s.bytes.empty()) return fx.done(m);
    if (m.open) {
        panel_input(m, s.bytes, fx);
    } else if (m.history) {
        std::string rest;
        scroll_input(m, s.bytes, fx, rest);
        if (!rest.empty()) live_input(m, rest, fx);
    } else {
        live_input(m, s.bytes, fx);
    }
    sync_mouse(m, fx);  // (a drag ended, the menu closed, ⌃B came and went)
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
        if (m.armed || m.confirm_tab) {  // ⌃B then Esc, or Esc to the bar's question (or a sequence that never finished): never mind
            if (m.key_rest.starts_with("\x1b[<")) {
                m.mouse_tail_until = m.now_ms + 3000;
                m.mouse_tail_fields = 3 - static_cast<int>(std::ranges::count(m.key_rest, ';'));
            }
            m.key_rest.clear();
            m.armed = false;
            m.confirm_tab = 0;
            if (std::exchange(m.picking_frame, false)) fx.send(proto::ShowNumbers{false});  // (⌃B w, then esc: the labels go)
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

/// Every second: was zero.vibe saved (from an editor, another zero)? Read it,
/// apply what changed, say what. A file that doesn't parse keeps the
/// settings as they were and says where it broke; on the settings page too.
Cmd Client::update(Model& m, ConfigCheck) {
    Fx fx;
    fx.cmds.push_back(Cmd::after("config", std::chrono::milliseconds(1000), ConfigCheck{}));
    const std::uint64_t now = config_stamp();
    if (now == m.config_stamp) return fx.done(m);
    m.config_stamp = now;
    std::ifstream in(Settings::path());
    if (!in) return fx.done(m);  // gone: keep what we have (the next change writes it again)
    std::ostringstream s;
    s << in.rdbuf();
    Settings::Report rep;
    const Settings next = Settings::parse(s.str(), Settings{}, &rep);
    m.config_problem = rep.problems.empty() ? std::string{} : rep.problems.front() + (rep.problems.size() > 1 ? " (+" + std::to_string(rep.problems.size() - 1) + " more)" : "");
    if (!rep.ok) {
        toast(m, "zero.vibe kept as it was: " + rep.problems.front(), fx);
        if (m.open) draw(m, fx);
        return fx.done(m);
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
    return fx.done(m);
}

/// A lone click on the history, and no second one followed: back to live.
Cmd Client::update(Model& m, ClickEnd c) {
    Fx fx;
    if (c.gen == m.hclick_gen && m.history && !m.open && !m.find_typing) end_scroll(m, fx);
    return fx.done(m);
}

/// A theme's cross-fade, one frame on: the palette a step nearer the new one.
Cmd Client::update(Model& m, ThemeStep) {
    Fx fx;
    if (m.theme_fade <= 0) return fx.done(m);
    --m.theme_fade;
    const float t = 1.f - static_cast<float>(m.theme_fade) / static_cast<float>(kThemeSteps);
    ui::use_palette(ui::blend(m.theme_from, m.theme_to, 1.f - (1.f - t) * (1.f - t)));  // ease-out
    if (m.theme_fade > 0) fx.cmds.push_back(Cmd::after("theme", kThemeFrame, ThemeStep{}));
    draw(m, fx);  // (only the cells that changed go out)
    return fx.done(m);
}

/// The menu's fade, one frame on: brighter, until it's done.
Cmd Client::update(Model& m, Frame) {
    Fx fx;
    if (!m.open || m.anim <= 0) {
        m.anim = 0;
        return fx.done(m);
    }
    --m.anim;
    if (m.anim > 0) fx.cmds.push_back(Cmd::after("fade", kFadeFrame, Frame{}));
    fx.out += m.outer.ui_begin();
    draw_panel(m, fx);  // (only the cells that changed colour go out)
    fx.out += m.outer.ui_end() + "\x1b[?25l";
    return fx.done(m);
}

/// The help screen's light, a frame on: redraw the panel (only the logo's
/// cells change), and come back fast while it's crossing, else for the next.
Cmd Client::update(Model& m, Shine) {
    Fx fx;
    if (!m.open || m.mode != PanelMode::keys || m.shine_at == 0) {
        m.shine_at = 0;
        return fx.done(m);
    }
    const std::int64_t t = (steady_ms() - m.shine_at) % kShineEvery;
    fx.cmds.push_back(Cmd::after("shine", t < kShineMs ? kShineFrame : std::chrono::milliseconds(kShineEvery - t), Shine{}));
    fx.out += m.outer.ui_begin();
    Fx scratch;  // (draw_panel's own timer request: already scheduled above)
    draw_panel(m, scratch);
    fx.out += scratch.out;
    fx.out += m.outer.ui_end() + "\x1b[?25l";
    return fx.done(m);
}

/// The chip's light, a frame on; one last frame without it, then stop.
Cmd Client::update(Model& m, BarShine) {
    Fx fx;
    if (m.chip_at == 0) return fx.done(m);
    if (steady_ms() - m.chip_at < kChipShineMs) fx.cmds.push_back(Cmd::after("chip-shine", kChipFrame, BarShine{}));
    else m.chip_at = 0;
    draw_bar(m, fx);
    if (m.open) fx.out += "\x1b[?25l";
    return fx.done(m);
}

/// A machine that hasn't answered in 10 s: stop asking; it counts as unreachable.
Cmd Client::update(Model& m, ProbeLate l) {
    Fx fx;
    fx.cmds.emplace_back(Probe{l.host, true});  // (still asking: stop; it answers RemoteList, not ok)
    return fx.done(m);
}

/// A machine answered (or the asking failed): its windows join the menu.
Cmd Client::update(Model& m, RemoteList r) {
    Fx fx;
    auto& st = m.remote[r.host];
    if (r.ok) {
        st.status = RemoteState::Status::ok;
        st.windows = parse_remote(r.tsv);
    } else {
        st.status = RemoteState::Status::unreachable;
    }
    if (m.open) draw(m, fx);  // (machines come after your windows: the selection doesn't move)
    return fx.done(m);
}

/// The clock: redraw the bar on the minute. And while the menu shows a
/// command running, every second, so its timer counts.
Cmd Client::update(Model& m, Pulse p) {
    Fx fx;
    if (p.probe) {  // the terminal never answered: it doesn't scroll for us (yet)
        if (m.kitty == Model::KittyRc::asking) m.kitty = Model::KittyRc::no;
        return fx.done(m);
    }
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
        return fx.done(m);
    }
    if (m.settings.clock()) {
        draw_bar(m, fx);
        if (m.open) fx.out += "\x1b[?25l";
        schedule_clock(m, fx);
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
                if (!m.painted && m.window && !m.outer.screen().sync_active()) {
                    m.painted = true;  // the window is on screen: now it can be offered over
                    if ((m.welcome && !m.windows.list.empty()) || !m.tour_path.empty()) offer_waiting(m, fx);
                }
            } else if constexpr (std::is_same_v<T, proto::Sizing>) {
                const bool was_here = m.sizing.here || m.sizing.tab != msg.tab;
                m.sizing = msg;
                if (msg.tab == m.tab && was_here && !msg.here)
                    toast(m, "another terminal is in use: the tab has its size · type here to take it back", fx);
                else if (!m.open) draw_bar(m, fx);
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
                if (m.open) close_panel(m, fx);
                end_scroll(m, fx);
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
                ensure_mode(m, fx);
            } else if constexpr (std::is_same_v<T, proto::Attached>) {
                if (m.kitty == Model::KittyRc::asking && !m.kitty_sent) {  // may we scroll the terminal's own scrollback?
                    m.kitty_sent = true;
                    fx.out += native_probe(m);
                    // WezTerm without zero's lines says nothing: no answer in a moment is a no
                    if (m.native == Model::Native::wezterm) fx.cmds.push_back(Cmd::after("native-probe", std::chrono::milliseconds(1500), Pulse{0, false, false, true}));
                }
                if (msg.tab != m.tab) native_live(m, fx);  // another tab: its screen is live
                const bool other_window = m.window && m.window != msg.window;
                if (msg.tab != m.tab) {
                    // Another tab: the old one's history view, held output and
                    // selection are about a screen that's going away (the
                    // resync that follows repaints everything).
                    m.history = false;
                    m.scroll_off = 0;
                    m.find.clear();
                    m.find_typing = false;
                    m.find_at = -1;
                    m.selected_any = m.selecting = false;
                    m.link.reset();  // (the new tab's repaint covers both)
                    settle_input(m, fx);
                    if (!m.open) m.held_output.clear();
                }
                m.window = msg.window;
                m.window_name = msg.name;
                m.tab = msg.tab;
                m.split = msg.split;
                ensure_mode(m, fx);  // before its screen arrives
                if (!m.handle_path.empty()) fx.cmds.emplace_back(Remember{m.handle_path, msg.name});
                maya::platform::set_env("ZERO_RECONNECTS", "");  // connected: a later loss gets fresh tries
                if (!m.key_rest.empty() && !m.open) live_input(m, "", fx);  // keys typed while we connected
                m.outer.reset_tab();
                if (!m.clock_started) {
                    m.clock_started = true;
                    schedule_clock(m, fx);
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
                m.windows = std::move(msg);
                // tabs that are gone: what this terminal remembered of them, too
                {
                    std::vector<std::uint32_t> alive;
                    for (const auto& w : m.windows.list)
                        for (const auto& t : w.tabs) alive.push_back(t.id);
                    std::ranges::sort(alive);
                    std::erase_if(m.seen, [&](const auto& kv) { return !std::ranges::binary_search(alive, kv.first); });
                }
                if (const auto* w = my_window(m))
                    for (const auto& t : w->tabs)
                        if (t.id == m.tab) m.seen[t.id] = t.active_ms;
                if (m.open && m.windows.list.empty()) close_panel(m, fx);
                schedule_menu_tick(m, fx);  // (keyed: one timer, however often the list comes)
                if (m.welcome && m.window && m.painted) offer_waiting(m, fx);
                draw(m, fx);
            } else if constexpr (std::is_same_v<T, proto::TabsChanged>) {
                // A few tabs' activity: just them, in place (O(what changed)).
                // Their place, name and label stay as the last full list said.
                const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                bool live = false, mine = false;
                for (auto& c : msg.tabs) {
                    for (auto& w : m.windows.list) {
                        const auto tab = std::ranges::find(w.tabs, c.id, &proto::TabInfo::id);
                        const auto buffer = std::ranges::find(w.buffers, c.id, &proto::BufferInfo::id);
                        if (tab == w.tabs.end() && buffer == w.buffers.end()) continue;
                        if (c.running && !c.command.empty() && c.took_ms > 0) c.started_ms = now - c.took_ms;
                        if (c.quiet_ms >= 0 && c.id != m.tab) {
                            m.heard[c.id] = now - c.quiet_ms;
                            live = live || c.quiet_ms < ui::kLiveMs;
                        }
                        if (buffer != w.buffers.end()) {
                            buffer->cwd = c.cwd;
                            buffer->program = c.program;
                            buffer->title = c.title;
                            buffer->active_ms = c.active_ms;
                            buffer->created_ms = c.created_ms;
                            buffer->running = c.running;
                            if (tab == w.tabs.end()) buffer->screen = std::move(c.screen);  // hidden shells have no TabInfo row to carry their live screen
                        }
                        if (tab != w.tabs.end()) {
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
                else if (mine) draw_bar(m, fx);
            } else if constexpr (std::is_same_v<T, proto::Notice>) {
                if (msg.level != proto::Level::info && m.settings.notify())
                    fx.out += osc_notify(m, msg.where.empty() ? "zero" : "zero · " + msg.where, msg.text);
                toast(m, msg.text, fx);
            } else if constexpr (std::is_same_v<T, proto::Wheel>) {
                if (m.outer.fullscreen() && !m.open) scroll_by(m, msg.delta, fx);
            } else if constexpr (std::is_same_v<T, proto::FrameSelect>) {
                if (msg.seq == 0) {  // the frame whose history was requested
                    if (msg.w > 0 && msg.h > 0) {
                        m.history_in_frame = true;
                        m.history_x = msg.x;
                        m.history_y = msg.y;
                        m.history_w = msg.w;
                        m.history_h = msg.h;
                    }
                    return;
                }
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
                m.hist_inflight = false;
                // output came since the place was counted: the same text is further up -- the
                // view (and its selection) follow it, as native scrollback stays on what you read
                if (m.hist_pushed > 0 && msg.pushed > m.hist_pushed) {
                    const int shift = static_cast<int>(std::min<std::uint64_t>(msg.pushed - m.hist_pushed, 1u << 30));
                    m.scroll_off += shift;
                    for (Outer::Span* s : {&m.hsel, &m.hanchor}) s->r0 -= shift, s->r1 -= shift;
                    m.hlink.reset();
                }
                m.hist_pushed = msg.pushed;
                m.scroll_total = msg.total;
                // the server decides the place only for a search jump, or at the top; otherwise
                // this reply may be older than wheel turns since (their views are on the way)
                if (msg.match >= 0 || msg.missed) m.scroll_off = msg.offset;
                else m.scroll_off = std::min(m.scroll_off, msg.total);
                if (msg.match >= 0 && !msg.missed) m.find_at = msg.match;
                if (m.scroll_off == 0 && m.find.empty() && !m.find_typing) return end_scroll(m, fx);
                m.hview = std::move(msg);
                draw_history(m, fx, false);  // (only rows that changed: nothing else paints there while it shows)
                if (m.hist_stale) refresh_history(m, fx);  // more output came meanwhile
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
    // the history view was laid out for the old size: back to live (the
    // repaint that follows covers its rows)
    m.history = false;
    m.scroll_off = 0;
    m.find.clear();
    m.find_typing = false;
    m.find_at = -1;
    settle_input(m, fx);
    m.selected_any = false;
    m.link.reset();  // (the terminal reflowed: the repaint covers it)
    m.bar_hover = {};
    m.hover = {};
    fx.out += m.outer.adopt();  // (before the repaint covers them: up into the scrollback, kept)
    fx.out += m.outer.resize(w.size);
    if (!m.held_output.empty() && !was_open) {
        fx.out += m.outer.program(m.held_output);
        m.held_output.clear();
    }
    fx.send(proto::Resize{m.outer.program_size()});
    fx.send(proto::Redraw{});
    if (was_open) {
        // The menu stays: settle the bar for the new size, then lay the
        // panel out again (its layout follows the width). The program's
        // repaint waits, like any output while the menu is open.
        // The reflow left pieces of the old panel around: put every row back
        // as the program has it first.
        m.panel_cv = {};
        m.staged = stage_ok(m);  // grown into it, or out of it
        repin(m);
        fx.out += m.outer.ui_begin() + m.outer.restore_rows(0, m.outer.full().rows - 1) + m.outer.place_bar() + m.outer.ui_end();
        draw(m, fx);
    } else {
        draw_bar(m, fx);
    }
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
        if (!m.handle_path.empty()) argv.insert(argv.end(), {"--handle", m.handle_path.substr(paths::last_sep(m.handle_path) + 1)});
        // where things stand, for the zero that comes up here
        static constexpr char hex[] = "0123456789abcdef";
        std::string typed;
        for (const unsigned char ch : m.typed_hold) typed += {hex[ch >> 4], hex[ch & 15]};
        maya::platform::set_env("ZERO_RESUME", std::to_string(m.outer.fullscreen() ? 0 : m.outer.foreign()) + " " +
                                                   (m.restart_in_use ? "1" : "0") + " " + (m.version.empty() ? "-" : m.version) + " " +
                                                   (typed.empty() ? "-" : typed));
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
        if (!m.handle_path.empty()) argv.insert(argv.end(), {"--handle", m.handle_path.substr(paths::last_sep(m.handle_path) + 1)});
        fx.cmds.emplace_back(Farewell{"the server stopped (" + l.why + ") · bringing " + m.window_name + " back",
                                      bye + goodbye(m), std::move(argv)});
        fx.cmds.push_back(Cmd::quit(1));
        return fx.done(m);
    }
    fx.cmds.emplace_back(Farewell{"lost the server: " + l.why, bye + goodbye(m)});
    fx.cmds.push_back(Cmd::quit(1));
    return fx.done(m);
}

}  // namespace zero::client
