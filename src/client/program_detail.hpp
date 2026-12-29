#pragma once
// The client's pure logic, shared between the files it's split into
// (program*.cpp): its types and every helper, declared once here. Private
// to src/client: nothing outside includes it.

// The client's pure logic: the prefix key, the tab bar, the panel, the mouse.

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <sstream>

#include "zero/core/frame_key.hpp"
#include "zero/core/glyph.hpp"
#include "zero/core/paths.hpp"
#include "zero/core/text.hpp"
#include "zero/sys/sys.hpp"
#include "zero/ui/fuzzy.hpp"

#include <toe/term/paint.hpp>
#include <toe/term/update.hpp>

#include <maya/terminal/replies.hpp>  // the terminal's answers, told apart from typing: maya's

#include "zero/client/client.hpp"
#include "zero/client/keys.hpp"
#include "zero/term/snapshot.hpp"

namespace zero::client::detail {

using Cmd = Client::Cmd;
using Model = Client::Model;
using keys::Key;
using keys::Special;
using ui::Hit;
using ui::PanelMode;
constexpr std::size_t kMaxHeld = 8u << 20;

/// Is there output the program wrote under a menu or a history view, to show when it goes?
[[nodiscard]] inline bool held_any(const Model& m) { return !m.held_output.empty() || m.held_lost; }

struct Fx {
    std::vector<Cmd> cmds;
    std::string out;  // terminal bytes, flushed as one frame
    bool typed = false;  // something goes to the program
    void send(proto::ClientMsg m) {
        typed = typed || std::holds_alternative<proto::Input>(m);
        cmds.emplace_back(Send{std::move(m)});
    }
    Cmd done(Model& m) {
        if (typed && !m.hist_leaving.empty()) {
            m.hist_leaving.clear();
            if (m.settings.live_view()) send(proto::ScrollEnd{m.tab});  // (typed into: live, for all that scroll along)
        }
        if (!out.empty()) {
            std::string f = m.outer.frame(std::move(out));
            if (ui::colors_256()) f = ui::nearest_colors(std::move(f));  // (programs are told 24-bit, whatever this terminal is)
            cmds.emplace_back(WriteTty{std::move(f)});
        }
        if (cmds.empty()) return Cmd::none();
        if (cmds.size() == 1) return std::move(cmds.front());
        return Cmd::batch(std::move(cmds));
    }
};

struct Resolved {
    const proto::WindowInfo* window = nullptr;
    const proto::TabInfo* tab = nullptr;  // null: the window's own row
    int frame = -1;                       // a frame of `tab` (its place, 0-based)
};

constexpr std::int64_t kMenuWordMs = 8000;  // how long the bar says "⌃A menu" after a window opens
constexpr std::int64_t kFocusStaysMs = 600;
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

constexpr int kLendFirst = 350, kLendMax = 800, kStillScrolling = 600;
constexpr int kLendSelect = 15000;
constexpr auto kReplyWait = std::chrono::milliseconds(300);

const proto::WindowInfo* my_window(const Model& m);
void relabel(Model& m);
const proto::TabInfo* current_tab(const Model& m);
int tab_count(const Model& m);
const proto::TabInfo* tab_at(const Model& m, int i);
const proto::TabInfo* confirming(const Model& m);
std::vector<ui::Item> items(const Model& m);
int item_count(const Model& m);
int current_item(const Model& m);
int item_of_tab(const Model& m, int i);
Resolved resolve(const Model& m, int item);
bool frame_busy(const proto::TabInfo& t, int f);
std::string osc_notify(const Model& m, std::string_view title, std::string_view body);
std::vector<ui::SettingRow> setting_rows(const Model& m);
std::vector<ui::SettingSection> setting_sections(const Model& m);
int first_of_section(int s);
int section_of(int o);
proto::NewTab new_tab(const Model& m);
void settle_input(Model& m, Fx& fx);
void ensure_mode(Model& m, Fx& fx);
bool menu_timing(const Model& m);
void schedule_menu_tick(const Model& m, Fx& fx);
proto::Look look(const Model& m);
/// Tell the server this terminal's cell in px and whether it draws kitty
/// graphics, when that changed (pictures in split frames).
void send_pixels(Model& m, Fx& fx);
/// Show what the program wrote under a menu or a history view: in order; or, if there was more than is worth holding, the server's picture of the screen.
void release_held(Model& m, Fx& fx);
void read_config(Model& m, Fx& fx);
void apply_setting(Model& m, Opt o, Fx& fx);
void change_setting(Model& m, Opt o, int i, Fx& fx);
/// `redraw` false: what it says may have changed, nothing touched it on the terminal -- only the cells that differ.
void draw_bar(Model& m, Fx& fx, bool relayout = true, bool redraw = true);
int list_rows(const Model& m, int nitems);
void clamp_selection(Model& m);
void draw_panel(Model& m, Fx& fx);
void draw(Model& m, Fx& fx);
void toast(Model& m, std::string text, Fx& fx);
std::string clear_selection(Model& m);
std::string osc52(std::string_view text, bool primary = false);
// program_clip.cpp: a tab's program and the clipboard
inline constexpr std::uint32_t kOwnClip = 0xFFFFFFFFu;  // (zero's own question: a middle click)
void note_paste_key(Model& m, std::string_view bytes);
void clip_ask(Model& m, proto::ClipAsk a, Fx& fx);
void clip_put(Model& m, const proto::ClipPut& p, Fx& fx);
bool clip_reply(Model& m, std::string_view r, Fx& fx);
bool clip_reply_open(const Model& m, std::string_view s);
void middle_paste(Model& m, Fx& fx);
std::vector<std::string> copy_argv(bool primary);
void paste_text(const Model& m, std::string text, Fx& fx);
inline constexpr std::size_t kCopyMax = 64u << 20;  // the most one copy holds (client.cpp's copier stops there too)
bool copy(Model& m, std::string text, Fx& fx);
void open_panel(Model& m, Fx& fx, PanelMode mode = PanelMode::list);
void repin(Model& m);
void hide_pictures(Model& m, Fx& fx);
void show_pictures(Model& m, Fx& fx);
void close_panel(Model& m, Fx& fx);
void begin_input(Model& m, PanelMode mode, int target, std::string initial, Fx& fx);
void select_tab(Model& m, int i, Fx& fx);
void open_item(Model& m, int item, Fx& fx);
/// A panel row by what it is: a tab (or a frame of it), or a window.
struct RowId {
    std::uint32_t tab = 0;
    int frame = -1;
    std::uint32_t window = 0;
    bool operator==(const RowId&) const = default;
};
RowId row_id(const Model& m, int item);
void follow_rows(Model& m, const RowId& was, bool on_new, Fx& fx);
void note_target(Model& m, int item);
int target_item(const Model& m);
void close_item(Model& m, int item, Fx& fx);
bool tab_is_busy(const proto::TabInfo& t);
void activate(Model& m, ui::Target t, Fx& fx);
void refresh_found(Model& m);
void begin_search(Model& m, Fx& fx);
void end_search(Model& m, Fx& fx);
void run_found(Model& m, int i, Fx& fx);
void commit_input(Model& m, Fx& fx);
void edit_line(std::string& s, const Key& k);
void panel_key(Model& m, const Key& k, Fx& fx);
std::optional<Mouse> parse_sgr_mouse(std::string_view seq);
std::optional<Mouse> classic_mouse(std::string_view seq, int& down);
ui::Target hit_at(const Model& m, int x1, int y1);
void panel_mouse(Model& m, const Mouse& ev, Fx& fx);
std::size_t sgr_report_len(std::string_view s);
void panel_input(Model& m, std::string_view in, Fx& fx);
void run_action(Model& m, keys::Action a, Fx& fx);
std::int64_t steady_ms();
bool view_unsure(const Model& m);
void set_pointer(Model& m, std::string_view shape, Fx& fx);
std::string reset_pointer(Model& m);
bool sel_has_row(const Model& m, int r);
std::string unlink(Model& m);
void hover_link(Model& m, std::optional<Outer::Link> l, Fx& fx);
std::string goodbye(Model& m);
void keep_selection(Model& m, Fx& fx);
void lend_mouse(Model& m, Fx& fx, int ms = 0);
void take_mouse(Model& m, Fx& fx);
bool holds_mouse(const Model& m);
void sync_mouse(Model& m, Fx& fx);
int sel_last_row(const Model& m);
Outer::Span ordered(Outer::Span a, Outer::Span b);
void paint_sel(Model& m, Outer::Span next, Fx& fx);
Outer::Span unit_at(const Model& m, int r, int c);
void finish_selection(Model& m, Fx& fx);
void open_link(Model& m, const std::string& url, Fx& fx);
void end_scroll(Model& m, Fx& fx, bool leaving = false);
void close_scroll(Model& m, Fx& fx);
void end_view(Model& m, Fx& fx, bool tell = true);
void follow_view(Model& m, const proto::Follow& f, Fx& fx);
void count_from(Model& m, std::uint64_t pushed);
void wheel_frame(Model& m, std::uint32_t of, int delta, Fx& fx);
void switch_places(Model& m, std::uint32_t from);
void return_to_place(Model& m, Fx& fx);
void forget_history(Model& m);
std::uint16_t view_rows(const Model& m);
void refresh_history(Model& m, Fx& fx, bool again = false);
bool reads_apart(const Model& m);
std::vector<std::string> hv_cells(const Model& m, int y);
bool hv_wrapped(const Model& m, int y);
std::string hv_text(const Model& m, Outer::Span s);
Outer::Span hv_word(const Model& m, int y, int c);
std::optional<Outer::Link> hv_link(const Model& m, int y, int c);
bool hv_in(const Outer::Span& s, int r, int c);
void draw_history(Model& m, Fx& fx, bool whole);
void hist_mouse(Model& m, const Mouse& ev, Fx& fx);
void scroll_by(Model& m, int delta, Fx& fx);
void find_next(Model& m, int dir, Fx& fx);
void begin_find(Model& m, Fx& fx);
bool keyboard_select(Model& m, std::string_view r, std::size_t& i, Fx& fx);
void scroll_input(Model& m, std::string_view input, Fx& fx, std::string& rest);
void live_mouse(Model& m, const Mouse& ev, std::string& out, Fx& fx);
void live_input(Model& m, std::string_view input, Fx& fx);
void strip_replies(Model& m, std::string& in, Fx& fx);
bool attach_answered(const Model& m);
void attach_settle(Model& m, Fx& fx);
void program_output(Model& m, std::string_view bytes, Fx& fx);

}  // namespace zero::client::detail
