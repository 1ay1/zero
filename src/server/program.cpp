// The server's pure logic: windows and their tabs, clients, and the choice
// between passthrough (native scrollback) and repaint. No fd in sight.
//
// A window is what a terminal shows; it holds tabs, each a shell. A bare
// `zero` opens the most recently used window, even if another terminal shows
// it already; when there is no window yet, it creates one. Detaching leaves
// the window and all its tabs running. Two terminals can show the same window
// (`zero <name>` on both): one that switches tabs takes along those that were
// on the same tab with it, like a mirrored screen -- not one that is being
// typed in, or went to a tab of its own.

#include <algorithm>
#include <array>
#include <optional>
#include <cstdlib>
#include <cstring>
#include <toe/input/mouse.hpp>  // a click into a pane, as its program asked for it
#include <toe/term/clipboard.hpp>
#include <toe/term/paint.hpp>
#include <toe/term/update.hpp>
#include <toe/term/width.hpp>
#include <ctime>

#include "zero/core/frame_key.hpp"
#include "zero/core/glyph.hpp"
#include "zero/core/paths.hpp"
#include "zero/core/shells.hpp"
#include "zero/core/text.hpp"

#include "zero/server/server.hpp"

namespace zero::server {

namespace {

std::string first_line(std::string s, std::size_t max);

using Cmd = Server::Cmd;
using Model = Server::Model;

constexpr int kScrollback = 10000;
/// Inline, a tab's history streams into your terminal's scrollback when a
/// terminal first shows it: the newest this many bytes of it, at most.
constexpr std::size_t kReplayBytes = 2u << 20;
/// Every tab's history together, in lines: a full line is ~3 KB at 120
/// columns, so this keeps zero near 600 MB however many busy tabs there
/// are -- each tab keeps kScrollback while there are few, less as there are
/// many, never under kMinScrollback (what a restart brings back is less).
constexpr std::size_t kHistoryBudget = 200'000;
constexpr std::size_t kMinScrollback = 1'000;
/// Re-capping copies a tab's history: at most this many tabs a tick.
constexpr int kRecapPerTick = 2;

/// The history each tab keeps, with `n` tabs (rounded, so a tab more or
/// less doesn't re-cap them all).
std::size_t history_cap_for(std::size_t n) {
    const std::size_t share = kHistoryBudget / std::max<std::size_t>(n, 1);
    return std::clamp<std::size_t>(share / 500 * 500, kMinScrollback, kScrollback);
}

/// Effects for one step, in order.
struct Fx {
    std::vector<Cmd> cmds;
    TabId source{};  // the pty whose output is being handled (for backpressure)

    void send(const Client& c, const proto::ServerMsg& msg) {
        std::string f;
        wire::append_frame(f, msg);
        cmds.emplace_back(ToClient{c.id, c.tab, std::move(f), source, c.attach_mode && !c.synced});
    }
    void output(const Client& c, std::string bytes) {
        // (a frame carries 64 MiB at most, wire::kMaxLen: more -- a tab of big
        // pictures, sent whole to a terminal that just opened it -- goes as
        // several; to the terminal they're one stream, as a shell's output is)
        constexpr std::size_t kMost = 32u << 20;
        if (bytes.size() > kMost) {
            for (std::size_t at = 0; at < bytes.size(); at += kMost) send(c, proto::Output{bytes.substr(at, kMost)});
            return;
        }
        if (!bytes.empty()) send(c, proto::Output{std::move(bytes)});
    }
    void notice(const Client& c, proto::Level lv, std::string where, std::string text) {
        send(c, proto::Notice{lv, std::move(where), std::move(text)});
    }
    Cmd done() {
        if (cmds.empty()) return Cmd::none();
        if (cmds.size() == 1) return std::move(cmds.front());
        return Cmd::batch(std::move(cmds));
    }
};

/// Save the state now, in the background (defined with the saving, below).
void request_save(Model& m, Fx& fx);

// ── lookups ───────────────────────────────────────────────────────────────

Tab* find_tab(Model& m, TabId id) {
    auto it = m.tabs.find(id);
    return it == m.tabs.end() ? nullptr : &it->second;
}

Window* find_window(Model& m, WindowId id) {
    auto it = m.windows.find(id);
    return it == m.windows.end() ? nullptr : &it->second;
}

Window* find_window(Model& m, std::string_view name) {
    for (auto& [_, w] : m.windows)
        if (w.name == name) return &w;
    return nullptr;
}

std::uint32_t clients_of(const Model& m, WindowId wid) {
    std::uint32_t n = 0;
    for (const auto& [_, c] : m.clients) n += c.attach_mode && c.window == wid;
    return n;
}

std::uint32_t viewers_of(const Model& m, TabId tid) {
    std::uint32_t n = 0;
    for (const auto& [_, c] : m.clients) n += c.attach_mode && c.tab == tid;
    return n;
}

/// The window a bare `zero` should open: the most recently used one,
/// regardless of whether another terminal is already showing it.
Window* most_recent(Model& m) {
    Window* best = nullptr;
    for (auto& [id, w] : m.windows)
        if (!best || w.used > best->used) best = &w;
    return best;
}

/// Record the last window shown by this terminal in persisted state.
void note_place(Model& m, Window& w, const std::string& place) {
    if (place.empty() || (!w.places.empty() && w.places.back() == place)) return;
    for (auto& [_, o] : m.windows) std::erase(o.places, place);  // (a terminal shows one window)
    w.places.push_back(place);
    if (w.places.size() > 16) w.places.erase(w.places.begin());
    m.layout_dirty = true;
}

/// The terminal in use on window `wid`: the one it was used in last (a key,
/// focus, a click), if it still shows it. The tab has its size; the others
/// mirror. None, when that terminal left or moved on: the tabs keep its size
/// -- where you worked last -- until one of those left is used.
Client* in_use(Model& m, WindowId wid) {
    Client* best = nullptr;
    for (auto& [_, c] : m.clients)
        if (c.attach_mode && c.window == wid && (!best || c.input_ms > best->input_ms)) best = &c;
    const Window* w = find_window(m, wid);
    return best && (!w || best->input_ms >= w->input_ms) ? best : nullptr;
}

/// ...on tab `t`: the one that has its size (each terminal can be on its own tab).
Client* in_use(Model& m, const Tab& t) {
    Client* best = nullptr;
    for (auto& [_, c] : m.clients)
        if (c.attach_mode && c.tab == t.id && (!best || c.input_ms > best->input_ms)) best = &c;
    return best && best->input_ms >= t.input_ms ? best : nullptr;
}

/// The terminal whose clipboard shell `t`'s programs have: the one in use on
/// its tab, else on its window.
Client* clip_of(Model& m, const Tab& t) {
    const Tab* root = t.split_of ? find_tab(m, t.split_of) : &t;
    Client* c = root ? in_use(m, *root) : nullptr;
    return c ? c : in_use(m, t.window);
}

/// Terminal `c` was used on the window it shows: that window remembers it.
void used_here(Model& m, const Client& c) {
    if (Window* w = c.window ? find_window(m, c.window) : nullptr) w->input_ms = std::max(w->input_ms, c.input_ms);
}

/// Every shell window `wid` holds (its tabs, and their frames' shells).
std::vector<TabId> tabs_of(const Model& m, WindowId wid) {
    std::vector<TabId> out;
    for (const auto& [id, t] : m.tabs)
        if (t.window == wid) out.push_back(id);
    return out;
}

template <class F>
void each_viewer(Model& m, TabId tid, F&& f) {
    for (auto& [_, c] : m.clients)
        if (c.attach_mode && c.tab == tid) f(c);
}

template <class F>
void each_client_of(Model& m, WindowId wid, F&& f) {
    for (auto& [_, c] : m.clients)
        if (c.attach_mode && c.window == wid) f(c);
}

std::string base_name(std::string_view path) {
    path = paths::trim_seps(path);
    const auto slash = paths::last_sep(path);
    std::string b{slash == path.npos ? path : path.substr(slash + 1)};
    for (char& ch : b)
        if (ch == ' ' || ch == '.' || ch == ':') ch = '-';
    while (!b.empty() && b.front() == '-') b.erase(0, 1);
    return b;
}

std::string unique_window_name(Model& m, std::string want, std::string_view cwd) {
    if (want.empty()) want = base_name(cwd);
    if (want.empty()) want = "main";
    if (!find_window(m, want)) return want;
    for (int i = 2;; ++i) {
        std::string n = want + "-" + std::to_string(i);
        if (!find_window(m, n)) return n;
    }
}

/// A zero inside a tab says hello and goodbye (OSC 7777;zero;on / off): the
/// last one in `bytes` -- 1 on, 0 off, -1 none.
inline constexpr std::string_view kZeroOn = "\x1b]7777;zero;on", kZeroOff = "\x1b]7777;zero;off";
int zero_word(std::string_view bytes) {
    const std::string_view stem = kZeroOn.substr(0, kZeroOn.size() - 1);  // "...;o": n or ff follows
    for (auto at = bytes.rfind(stem); at != bytes.npos; at = at ? bytes.rfind(stem, at - 1) : bytes.npos) {
        const auto rest = bytes.substr(at + stem.size());
        if (rest.starts_with("n")) return 1;
        if (rest.starts_with("ff")) return 0;
    }
    return -1;
}
/// The end of `bytes` when it's the start of such a word, cut short by the
/// read: it waits for the rest.
std::string_view cut_zero_word(std::string_view bytes) {
    const auto tail = bytes.substr(bytes.size() > kZeroOff.size() - 1 ? bytes.size() - (kZeroOff.size() - 1) : 0);
    const auto esc = tail.rfind('\x1b');
    if (esc == tail.npos) return {};
    const auto cut = tail.substr(esc);
    return (cut.size() < kZeroOn.size() && kZeroOn.starts_with(cut)) || (cut.size() < kZeroOff.size() && kZeroOff.starts_with(cut)) ? cut : std::string_view{};
}

/// %XX escapes undone (a URI's path); anything that isn't a valid escape stays as it is.
std::string percent_decoded(std::string_view s) {
    const auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && hex(s[i + 1]) >= 0 && hex(s[i + 2]) >= 0) {
            out.push_back(static_cast<char>(hex(s[i + 1]) * 16 + hex(s[i + 2])));
            i += 2;
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

/// The end of `s`, at most `n` bytes, starting on a character.
std::string_view tail_of(std::string_view s, std::size_t n) {
    if (s.size() <= n) return s;
    s.remove_prefix(s.size() - n);
    while (!s.empty() && (static_cast<unsigned char>(s.front()) & 0xC0) == 0x80) s.remove_prefix(1);
    return s;
}

/// The folder a tab is in. `here`: to start something in (a new tab, a
/// frame, its shell again after a reboot) -- a folder on this machine.
std::string tab_cwd(const Tab& t, bool here = false) {
    // (a program sets OSC 7: megabytes of it would cost every redraw of every panel; a folder's end is what's read)
    std::string cwd(tail_of(t.working_dir().empty() ? std::string_view(t.cwd) : std::string_view(t.working_dir()), 16384));
    if (cwd.starts_with("file://")) {  // OSC 7 gives a URI: file://host/path
        const auto slash = cwd.find('/', 7);
        // (another machine's folder -- an ssh session there says where IT is --
        // isn't a folder here: the one the system says this tab's job is in)
        if (here && !sys::is_this_host(std::string_view(cwd).substr(7, slash == cwd.npos ? cwd.npos : slash - 7)))
            return std::string(tail_of(t.cwd, 4096));
        cwd = slash == cwd.npos ? std::string{} : percent_decoded(std::string_view(cwd).substr(slash));
        // (Windows: file://host/C:/Users/... -- the drive, not a root slash)
        if (cwd.size() > 2 && cwd[0] == '/' && cwd[2] == ':' && paths::is_sep('\\')) cwd.erase(0, 1);
    }
    return std::string(tail_of(cwd, 4096));
}

bool is_shell(std::string_view p) { return is_shell_name(p); }

/// What a tab is called: its name if you gave it one, else what runs in it,
/// else where it is -- like a terminal emulator's tab title.
std::string label_of(const Tab& t) {
    if (!t.name.empty()) return t.name;
    // (a program's name, a folder's: whatever they hold, never a control --
    // a label is written into a terminal)
    if (!is_shell(t.program)) return text::plain(t.program);
    std::string b = text::plain(base_name(tab_cwd(t)));
    if (paths::is_home(tab_cwd(t))) b = "~";
    return b.empty() ? std::string("shell") : b;
}

std::string where(const Model& m, const Tab& t) {
    const auto it = m.windows.find(t.window);
    const std::string w = it == m.windows.end() ? std::string{} : it->second.name;
    return w.empty() ? label_of(t) : w + " · " + label_of(t);
}

std::string title_prefix(const Model& m, const Tab& t) {
    const auto it = m.windows.find(t.window);
    return it == m.windows.end() ? std::string{} : "[" + text::plain(it->second.name) + "] ";
}

// ── split panes ───────────────────────────────────────────────────────────
//
// A tab can be split into panes, each a shell (a Tab of its own, owned by
// the split tab, not listed in the window). The server draws them: each
// pane's screen painted into its rectangle (only the rows that changed),
// borders between them -- the focused pane's in the accent -- and the
// focused pane's cursor and modes. Fullscreen only: the client switches
// to it for as long as a tab is split.

/// Several frames: the server composes them, fullscreen.
bool is_split(const Tab& t) { return t.layout.size() > 1; }

Tab* root_of(Model& m, Tab& t) { return t.split_of ? find_tab(m, t.split_of) : &t; }

/// The buffer a tab of ONE frame shows: its own (no layout), or another
/// (a layout of one leaf) -- inline either way, as if it were its own.
template <class M, class T>
T* shown_of(M& m, T& t) {
    if (t.layout.size() == 1 && t.layout.front().buffer)
        if (const auto it = m.tabs.find(t.layout.front().buffer); it != m.tabs.end()) return &it->second;
    return &t;
}

int leaf_index(const std::vector<FrameNode>& L, std::uint32_t frame);

/// The buffer keys go to: the focused frame's.
Tab* focused(Model& m, Tab& root) {
    if (root.layout.size() <= 1) return shown_of(m, root);
    const int li = leaf_index(root.layout, root.focus_frame);
    Tab* f = li < 0 ? nullptr : find_tab(m, root.layout[static_cast<std::size_t>(li)].buffer);
    return f ? f : &root;
}

/// The space a tab's buffers have: its frames' (several), else the one it shows.
template <class M, class T>
proto::Size tab_size(M& m, T& t) { return is_split(t) ? t.area : shown_of(m, t)->size; }

/// Is `t` (a tab) showing shell `b` in one of its frames?
bool shows_buffer(const Tab& t, TabId b) {
    if (t.layout.empty()) return t.id == b;
    return std::ranges::any_of(t.layout, [&](const FrameNode& n) { return n.buffer == b; });
}

void leaves_of(const std::vector<FrameNode>& L, int n, std::vector<TabId>& out) {
    if (n < 0 || n >= static_cast<int>(L.size())) return;
    if (L[static_cast<std::size_t>(n)].buffer) return out.push_back(L[static_cast<std::size_t>(n)].buffer);
    leaves_of(L, L[static_cast<std::size_t>(n)].a, out);
    leaves_of(L, L[static_cast<std::size_t>(n)].b, out);
}

std::vector<TabId> frames_of(const Tab& root) {
    if (root.layout.empty()) return {root.id};
    std::vector<TabId> out;
    leaves_of(root.layout, 0, out);
    return out;
}

/// The layout's frame ids, in layout order.
void leaf_ids(const std::vector<FrameNode>& L, int n, std::vector<std::uint32_t>& out) {
    if (n < 0 || n >= static_cast<int>(L.size())) return;
    if (L[static_cast<std::size_t>(n)].buffer) return out.push_back(L[static_cast<std::size_t>(n)].frame);
    leaf_ids(L, L[static_cast<std::size_t>(n)].a, out);
    leaf_ids(L, L[static_cast<std::size_t>(n)].b, out);
}

/// The node of frame `frame` (-1: none).
int leaf_index(const std::vector<FrameNode>& L, std::uint32_t frame) {
    if (!frame) return -1;
    for (int i = 0; i < static_cast<int>(L.size()); ++i)
        if (L[static_cast<std::size_t>(i)].buffer && L[static_cast<std::size_t>(i)].frame == frame) return i;
    return -1;
}

/// Every leaf has a frame id (a leaf made by a restore, a hand-off: one now).
void ensure_frame_ids(Tab& t) {
    for (auto& n : t.layout)
        if (n.buffer && !n.frame) n.frame = t.next_frame++;
}

/// The tree again, without the nodes nothing points at.
void compact(std::vector<FrameNode>& L) {
    std::vector<FrameNode> out;
    const auto copy = [&](auto&& self, int n) -> int {
        const FrameNode src = L[static_cast<std::size_t>(n)];
        const int at = static_cast<int>(out.size());
        out.push_back(src);
        if (!src.buffer) {
            const int a = self(self, src.a);
            const int b = self(self, src.b);
            out[static_cast<std::size_t>(at)].a = a;
            out[static_cast<std::size_t>(at)].b = b;
        }
        return at;
    };
    if (!L.empty()) copy(copy, 0);
    L = std::move(out);
}

void remove_leaf(std::vector<FrameNode>& L, std::uint32_t frame) {
    const int li = leaf_index(L, frame);
    if (li < 0) return;
    if (li == 0) return L.clear();
    for (auto& n : L)
        if (!n.buffer && (n.a == li || n.b == li)) {
            const int sib = n.a == li ? n.b : n.a;
            n = L[static_cast<std::size_t>(sib)];
            break;
        }
    compact(L);
}

struct FrameRect {
    std::uint32_t frame;
    TabId buffer;
    int x, y, w, h;
};
struct Border {
    int x, y, len;
    bool vertical;
    int node;
};
struct Laid {
    std::vector<FrameRect> frames;
    std::vector<Border> borders;
    std::vector<std::array<int, 4>> area;  // per node: x, y, w, h
    bool titled = false;                   // each frame has a title line above it (row 0, or the border over it)
};

void lay_node(const std::vector<FrameNode>& L, int n, int x, int y, int w, int h, Laid& out) {
    out.area[static_cast<std::size_t>(n)] = {x, y, w, h};
    const FrameNode& nd = L[static_cast<std::size_t>(n)];
    if (nd.buffer) return out.frames.push_back({nd.frame, nd.buffer, x, y, std::max(w, 1), std::max(h, 1)});
    if (nd.across) {
        const int first = w < 3 ? std::max(w - 1, 1) : std::clamp((w - 1) * nd.pct / 100, 1, w - 2);
        out.borders.push_back({x + first, y, h, true, n});
        lay_node(L, nd.a, x, y, first, h, out);
        lay_node(L, nd.b, x + first + 1, y, std::max(w - first - 1, 1), h, out);
    } else {
        const int first = h < 3 ? std::max(h - 1, 1) : std::clamp((h - 1) * nd.pct / 100, 1, h - 2);
        out.borders.push_back({x, y + first, w, false, n});
        lay_node(L, nd.a, x, y, w, first, out);
        lay_node(L, nd.b, x, y + first + 1, w, std::max(h - first - 1, 1), out);
    }
}

Laid lay(const Tab& root) {
    Laid out;
    const int w = std::max<int>(root.area.cols, 1), h = std::max<int>(root.area.rows, 1);
    // Every frame says what it shows on the line above it: the tab's top row
    // for the frames along the top, the border between them for the rest --
    // one row for the whole tab. (Too small a tab: no titles.)
    const bool titled = h >= 6 && w >= 16;
    const int top = titled ? 1 : 0;
    out.titled = titled;
    if (titled) out.borders.push_back({0, 0, w, false, -1});  // (not a split: nothing to drag)
    if (root.zoom) {  // the focused frame alone
        if (const int li = leaf_index(root.layout, root.focus_frame); li >= 0)
            out.frames.push_back({root.focus_frame, root.layout[static_cast<std::size_t>(li)].buffer, 0, top, w, std::max(h - top, 1)});
        return out;
    }
    out.area.resize(root.layout.size());
    if (!root.layout.empty()) lay_node(root.layout, 0, 0, top, w, std::max(h - top, 1), out);
    // A tab too small for its splits (every frame is given a row, even past
    // the bottom): what's past the edge isn't drawn, and no frame says it's
    // wider or taller than the tab has room for -- its shell keeps the size it had.
    std::erase_if(out.frames, [&](const FrameRect& r) { return r.x >= w || r.y >= h; });
    for (auto& r : out.frames) {
        r.w = std::min(r.w, w - r.x);
        r.h = std::min(r.h, h - r.y);
    }
    return out;
}

const FrameRect* rect_of(const Laid& l, std::uint32_t frame) {
    for (const auto& r : l.frames)
        if (r.frame == frame) return &r;
    return nullptr;
}

/// The first row of buffer `b`'s screen a frame `h` rows tall shows: all of
/// it when it fits; else the bottom, or as far up as keeps its cursor in.
int crop_top(const Tab& b, int h) {
    const int rows = b.term()->screen.size().rows;
    if (rows <= h) return 0;
    return std::max(0, std::min(rows - h, static_cast<int>(b.term()->screen.cursor().row.v)));
}

/// Its frames as they should be: one frame showing its own buffer is no
/// layout at all; the focus is on a frame it has.
void normalize(Model&, Tab& t) {
    if (t.layout.size() == 1 && t.layout.front().buffer == t.id) t.layout.clear();
    if (t.layout.size() <= 1) t.zoom = false;
    ensure_frame_ids(t);
    if (!t.layout.empty() && leaf_index(t.layout, t.focus_frame) < 0) {
        std::vector<std::uint32_t> f;
        leaf_ids(t.layout, 0, f);
        t.focus_frame = f.empty() ? 0 : f.front();
    }
    if (t.layout.empty()) t.focus_frame = 0;
}

/// The most a screen is across and down: no terminal is 65535 cells wide, and
/// a grid that size is 4 billion cells (a damaged save or a hello can't ask for one).
constexpr std::uint16_t kMaxCols = 2000, kMaxRows = 1000;
proto::Size sane(proto::Size s) { return {std::min(s.cols, kMaxCols), std::min(s.rows, kMaxRows)}; }

/// A mouse report's column or row (from 1) as a cell (from 0): whatever
/// number came, one a screen could have.
int cell_of(std::int32_t at) { return std::clamp<std::int32_t>(at, 0, 1 << 16) - 1; }

/// The cell a terminal said, for the shells' pixel sizes ({} until one has).
std::uint16_t cell_px(const Model& m, bool tall = false) { return m.cell_known ? static_cast<std::uint16_t>(tall ? m.cell_h : m.cell_w) : std::uint16_t{0}; }

/// Terminal `c` shows buffer `b` inline and in step, and is about to stop
/// (another tab, another size than its own, fullscreen): what its scrollback
/// has of the buffer ends at its screen's first row, as that is now.
void note_shown(Client& c, Tab& b) {
    auto& tm = *b.term();
    Client::Shown sh;
    sh.pushed = tm.screen.pushed_rows();
    if (tm.screen.on_alt_screen()) {
        // (a full-screen program covers it: the screen it left, its first row -- as toe numbers it there)
        sh.marked = toe::term::set_mark(tm, c.id.v, tm.screen.primary_history_rows());
        sh.cols = tm.screen.size().cols;
    } else {
        const std::int64_t top = term::live_top(tm);
        std::int64_t start = top;  // (the row that starts its line: that one is itself again at any width)
        while (start > 0 && top - start < 4096 && tm.screen.wrapped_abs(start - 1)) --start;
        if (toe::term::set_mark(tm, c.id.v, start)) {
            sh.marked = true;
            sh.off = static_cast<int>(top - start);
            sh.cols = tm.screen.size().cols;
        }
    }
    c.shown[b.id.v] = sh;
}

/// The first row of buffer `b` terminal `c`'s scrollback doesn't have (as the
/// rows are numbered now); -1: nothing is known of what it has.
std::int64_t shown_from(Client& c, Tab& b) {
    const auto it = c.shown.find(b.id.v);
    if (it == c.shown.end()) return -1;
    const Client::Shown& sh = it->second;
    auto& tm = *b.term();
    const std::int64_t top = term::live_top(tm);
    if (sh.marked && !tm.screen.on_alt_screen())
        if (const auto at = toe::term::mark(tm, c.id.v)) {
            if (*at < 0) return 0;  // (its row fell out of the history: all there is)
            // the rows of that line's wrap it had: as many at this width (the
            // same, back at its own), and never past the line
            const int cols = tm.screen.size().cols;
            std::int64_t more = sh.cols == cols || cols <= 0 ? sh.off : static_cast<std::int64_t>(sh.off) * sh.cols / cols;
            std::int64_t row = *at;
            for (; more > 0 && row < top && tm.screen.wrapped_abs(row); --more) ++row;
            return std::min(row, top);
        }
    const std::uint64_t since = tm.screen.pushed_rows() - sh.pushed;
    return std::max<std::int64_t>(0, top - static_cast<std::int64_t>(std::min<std::uint64_t>(since, 1u << 30)));
}

/// Terminal `c`'s other mark in a buffer: the text it reads, scrolled back.
std::uint64_t reading_mark(ClientId c) { return 1ull << 32 | c.v; }

/// Terminal `c` reads `b` from `up` rows above `base`: that text is marked,
/// by the row that starts its line and how far into the line it is. `rows`: the
/// view's, whose text is kept too (0: the same text as before, found again).
void note_reading(Client& c, Tab& b, std::int64_t base, std::int64_t up, std::uint64_t told, int rows) {
    auto& tm = *b.term();
    auto& rd = c.readings[b.id.v];
    auto said = std::move(rd.said);
    rd = {.up = up, .told = told, .pushed = tm.screen.pushed_rows(), .wipes = b.wipes, .base = base, .said = std::move(said)};
    if (tm.screen.on_alt_screen()) return;
    const std::int64_t top = base - up;
    if (rows > 0) rd.said = term::said_text(tm, top, rows);
    std::int64_t start = top;
    while (start > 0 && top - start < 4096 && tm.screen.wrapped_abs(start - 1)) --start;
    rd.marked = toe::term::set_mark(tm, reading_mark(c.id), start);
    rd.off = static_cast<int>(top - start);
    rd.cols = tm.screen.size().cols;
}

/// A program clears its history and prints it anew in well under this.
constexpr std::int64_t kReprintMs = 1000;
/// ...and is through when it says so (a synchronized update), or is quiet this long.
constexpr std::int64_t kReprintQuietMs = 40;

/// `b` has a new size and its program is about to print its history anew for
/// it, as it did last time: what is there now is the old size's, about to go.
bool reprint_due(Tab& b, std::int64_t now) {
    if (b.reprint_ms <= 0 || b.resized_ms <= b.wiped_ms || b.term()->screen.on_alt_screen()) return false;
    const std::int64_t since = now - b.resized_ms;
    if (since >= 0 && since < std::clamp<std::int64_t>(3 * b.reprint_ms, 100, kReprintMs)) return true;
    b.reprint_ms = 0;  // (not this time: another program, perhaps)
    return false;
}
/// ...it is at it now.
bool reprinting(const Tab& b, std::int64_t now) {
    const std::int64_t since = now - b.wiped_ms;
    return since >= 0 && since < kReprintMs && (b.wiped_in_sync ? b.term()->screen.sync_active() : now - b.active_ms < kReprintQuietMs);
}

/// The program of `b` cleared its history since `c` was placed in it: the same
/// text again, where it is now. False: not there yet, but it may be coming.
bool settle_reading(Client& c, Tab& b, std::int64_t base, std::int64_t now) {
    auto& tm = *b.term();
    const auto it = c.readings.find(b.id.v);
    if (it == c.readings.end() || it->second.wipes == b.wipes || tm.screen.on_alt_screen()) return true;
    auto& rd = it->second;
    const std::int64_t since = now - b.wiped_ms;
    // (half of it printed, the text found could be another that is like it)
    if (reprinting(b, now)) return false;
    // (one that doesn't say when it is through may only have paused)
    const bool coming = since >= 0 && since < kReprintMs && !b.wiped_in_sync;
    if (coming && rd.looked_ms == b.active_ms) return false;  // (nothing new to look in)
    // as far up, of what there is now, as it was of what there was
    const std::int64_t about = rd.base > 0 ? base - rd.up * base / rd.base : 0;
    std::int64_t top = term::find_said(tm, rd.said, about);
    if (coming && top < 0) {
        rd.looked_ms = b.active_ms;
        return false;
    }
    if (top < 0) top = about;
    const std::int64_t up = std::max<std::int64_t>(rd.up > 0 && base > 0 ? 1 : 0, base - top);  // (all of it on the last screen at this size: still reading)
    note_reading(c, b, base, up, rd.told + static_cast<std::uint64_t>(up - rd.up), 0);
    return true;
}

/// How many rows above `base` that text is now.
std::int64_t reading_up(const Client& c, const Client::Reading& rd, Tab& b, std::int64_t base) {
    auto& tm = *b.term();
    if (rd.marked && !tm.screen.on_alt_screen())
        if (const auto at = toe::term::mark(tm, reading_mark(c.id)); at && *at >= 0) {
            const int cols = tm.screen.size().cols;
            std::int64_t more = rd.cols == cols || cols <= 0 ? rd.off : static_cast<std::int64_t>(rd.off) * rd.cols / cols;
            std::int64_t row = *at;
            for (; more > 0 && row < base && tm.screen.wrapped_abs(row); --more) ++row;
            return base - row;
        }
    return rd.up + static_cast<std::int64_t>(tm.screen.pushed_rows() - rd.pushed);  // (it fell out of the history: as far as what came since)
}

/// ...and it is in step with it again: nothing to remember.
void forget_shown(Client& c, Tab& b) {
    if (c.shown.erase(b.id.v)) toe::term::drop_mark(*b.term(), c.id.v);
}

/// Shell `b` takes `size`: its program is told, and its home tab's terminals
/// paint it again at the next tick (a terminal of another size mirrors it
/// until it's used).
void buffer_resized(Model& m, Tab& b, proto::Size size, Fx& fx) {
    if (size.cols < 2 || size.rows < 2 || b.size == size) return;
    Tab* h = root_of(m, b);
    // A terminal in step with it that keeps another size mirrors it from
    // here: its scrollback has the buffer up to its screen, as that is now.
    if (h && !is_split(*h) && shown_of(m, *h) == &b)
        each_viewer(m, h->id, [&](Client& c) {
            if (c.size != size && c.synced && c.primary_valid && !c.mode_fullscreen && c.inline_buffer == b.id) note_shown(c, b);
        });
    toe::term::resize(*b.term(), toe::Extent{size.cols, size.rows});
    b.size = size;
    fx.cmds.emplace_back(SizePty{b.id, size, cell_px(m), cell_px(m, true)});
    if (!h) return;
    const bool split = is_split(*h);
    if (!split && shown_of(m, *h) != &b) return;
    each_viewer(m, h->id, [&](Client& c) {
        c.mirror = {};
        if (split || c.size != size) {
            c.synced = false;
            c.dirty = true;
            m.mirrors_made = true;
        } else if (!c.synced) {
            c.rejoin = true;  // (the tab came to its size)
        }
    });
}

/// Each frame's shell takes the size of its rectangle (its program is told).
void apply_layout(Model& m, Tab& root, Fx& fx) {
    if (root.area.cols < 2 || root.area.rows < 2) return;  // no terminal has shown it yet: sizes come then
    for (const auto& r : lay(root).frames) {
        Tab* p = find_tab(m, r.buffer);
        const proto::Size size{static_cast<std::uint16_t>(r.w), static_cast<std::uint16_t>(r.h)};
        if (!p || p->size == size) continue;
        buffer_resized(m, *p, size, fx);
    }
}

void at(std::string& out, int row, int col) { out += "\x1b[" + std::to_string(row + 1) + ";" + std::to_string(col + 1) + "H"; }

/// The borders, with proper joints; those around the focused pane lit.
/// `only`: just what a title is written over, the line on top of that frame.
std::string borders(const Tab& root, const Laid& l, const FrameRect* only = nullptr) {
    const int W = root.area.cols, H = root.area.rows;
    if (l.borders.empty() || W <= 0 || H <= 0) return {};
    std::vector<std::uint8_t> g(static_cast<std::size_t>(W * H), 0);  // 1: vertical, 2: horizontal
    const auto cell = [&](int x, int y) -> std::uint8_t& { return g[static_cast<std::size_t>(y * W + x)]; };
    for (const auto& b : l.borders)
        for (int k = 0; k < b.len; ++k) {
            const int x = b.vertical ? b.x : b.x + k, y = b.vertical ? b.y + k : b.y;
            if (x >= 0 && x < W && y >= 0 && y < H) cell(x, y) |= b.vertical ? 1 : 2;
        }
    const FrameRect* f = rect_of(l, root.focus_frame);
    std::string out;
    int pen = -1;
    int next_x = -1, next_y = -1;  // where the cursor is left
    const int y0 = only ? std::max(only->y - 1, 0) : 0, y1 = only ? std::min(only->y, H) : H;
    const int x0 = only ? only->x : 0, x1 = only ? std::min(only->x + only->w, W) : W;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            if (!cell(x, y)) continue;
            const bool u = y > 0 && (cell(x, y - 1) & 1), d = y + 1 < H && (cell(x, y + 1) & 1);
            const bool lt = x > 0 && (cell(x - 1, y) & 2), rt = x + 1 < W && (cell(x + 1, y) & 2);
            const bool v = (cell(x, y) & 1) || u || d, hz = (cell(x, y) & 2) || lt || rt;
            const char* ch = "│";
            if (v && hz) {
                ch = u && d && lt && rt ? "┼" : u && d && rt ? "├" : u && d && lt ? "┤" : d && lt && rt ? "┬" : u && lt && rt ? "┴" : (cell(x, y) & 1) ? "│" : "─";
            } else if (hz) {
                ch = "─";
            }
            const bool lit = f && x >= f->x - 1 && x <= f->x + f->w && y >= f->y - 1 && y <= f->y + f->h;
            if (pen != lit) {
                // the terminal's own colours, never RGB: the server doesn't know
                // the client's theme, and Catppuccin mauve clashed with every
                // other one -- the focused pane's edge in the foreground, the
                // rest in bright black (a theme's "dim")
                out += lit ? "\x1b[0;39m" : "\x1b[0;90m";
                pen = lit;
            }
            if (x != next_x || y != next_y) at(out, y, x);
            out += ch;
            next_x = x + 1, next_y = y;
        }
    out += "\x1b[0m";
    return out;
}

/// What a frame's title says: its shell's name, what it runs, and -- when
/// it matters, in words -- that it's zoomed.
struct FrameTitle {
    std::string name;    // the shell, as the bar names a tab
    std::string note;        // dimmer, after it: in words
    std::string note_short;  // ...the same in symbols, when the words don't fit
    bool busy = false;       // something runs in it (a dot before the name)
};

FrameTitle frame_title(const Model& m, const Tab& root, const FrameRect& r);
std::string tab_ref(const Model& m, const Tab& t);
std::string first_line(std::string s, std::size_t max);

/// A command's line as it was typed: kept with its block from the moment the
/// shell said it began (the rows it stood on may have been drawn over, or
/// gone out of the history since); for a block without it (carried over a
/// restart), read back from those rows.
std::string typed_line(const toe::term::CommandBlock& b, const toe::term::Screen& scr, std::size_t max) {
    if (std::string line = first_line(b.line, max); !line.empty()) return line;
    if (b.input_row >= 0 && b.output_row > b.input_row) return first_line(scr.text_between_abs(b.input_row, b.output_row, b.input_col), max);
    return {};
}

/// What runs in a shell's tab right now, to offer again after a restart: the
/// command line the shell marked (OSC 133), else the program in front; ""
/// at a prompt, or for a tab that runs a program of its own (it starts again).
std::string running_in(const Tab& t) {
    if (is_shell(t.program) || (!t.command.empty() && !is_shell(base_name(t.command.front())))) return {};
    const auto& log = t.term()->commands;
    if (const auto* b = log.in_progress())
        if (std::string line = typed_line(*b, t.term()->screen, 400); !line.empty()) return line;
    return t.program;
}

/// The cells `s` takes on a screen: a wide glyph two, a mark none.
int cells_of(std::string_view s) {
    int w = 0;
    for (std::size_t i = 0; i < s.size();) {
        const glyph::Glyph g = glyph::next(s, i);
        i += g.len;
        w += g.width;
    }
    return w;
}

/// `s` in `n` cells at most: cut between characters (never inside one, nor
/// through a wide glyph), with "…" where the rest was.
std::string cut_to(std::string_view s, int n) {
    if (cells_of(s) <= n) return std::string(s);
    std::string o;
    int w = 0;
    for (std::size_t i = 0; i < s.size();) {
        const glyph::Glyph g = glyph::next(s, i);
        if (w + g.width > std::max(0, n - 1)) break;
        o += s.substr(i, g.len);
        i += g.len;
        w += g.width;
    }
    return o + "…";
}

/// Every frame's title, on the line above it (those that changed since this
/// terminal was sent them) -- the focused frame's lit, with its number: ⌃A w
/// and a digit (or a click on the title) go there.
std::string titles(const Model& m, const Tab& root, const Laid& l, Client& c) {
    if (!l.titled) return {};
    const auto rgb = [](std::uint32_t v) {
        return "\x1b[38;2;" + std::to_string(v >> 16) + ";" + std::to_string((v >> 8) & 255) + ";" + std::to_string(v & 255) + "m";
    };
    const bool themed = c.look.accent != 0;
    const std::string acc = themed ? rgb(c.look.accent) : "\x1b[1;39m";
    const std::string dim = themed ? rgb(c.look.dim) : "\x1b[0;90m";
    std::string out;
    std::vector<std::uint32_t> order;
    leaf_ids(root.layout, 0, order);
    for (const auto& r : l.frames) {
        const int room = r.w - 4;  // "─ " ... " ─"
        if (room < 3) continue;
        const bool lit = r.frame == root.focus_frame;
        const FrameTitle t = frame_title(m, root, r);
        int num = 0;
        for (std::size_t k = 0; k < order.size(); ++k)
            if (order[k] == r.frame) num = static_cast<int>(k) + 1;
        const char32_t key = frame_key::label(static_cast<std::uint32_t>(num));
        std::string head = key ? std::string(1, static_cast<char>(key)) + " " : std::string{};
        std::string name = t.name;
        std::string note = t.note.empty() ? std::string{} : "  " + t.note;
        const auto width = [](std::string_view s) { return cells_of(s); };
        const auto cut = [](const std::string& s, int n) { return cut_to(s, n); };
        const int dot = t.busy ? 2 : 0;
        if (width(head) + dot + width(name) + width(note) > room) note = t.note_short.empty() ? std::string{} : "  " + t.note_short;
        if (width(head) + dot + width(name) + width(note) > room) note.clear();
        if (width(head) + dot + width(name) > room) head.clear();
        name = cut(name, room - width(head) - dot);
        std::string line;
        at(line, r.y - 1, r.x + 1);
        line += "\x1b[0m";
        if (lit) {
            line += acc + "\x1b[1m " + head + (t.busy ? "● " : "") + name + "\x1b[22m" + dim + note + " \x1b[0m";
        } else {
            line += dim + " " + head + (t.busy ? "● " : "") + name + note + " \x1b[0m";
        }
        auto& shown = c.frame_rows[r.frame];
        if (shown.title == line) continue;
        if (!shown.title.empty()) {  // (the last one off the line)
            FrameRect under = r;
            under.x += 1;
            under.w = std::min(shown.title_w, r.w - 1);
            out += borders(root, l, &under);
        }
        out += line;
        shown.title = std::move(line);
        shown.title_w = width(head) + dot + width(name) + width(note) + 2;
    }
    return out;
}

/// A split tab as one screen, for the menu's preview: every pane's rows in
/// its rectangle, borders between them.
proto::ScreenShot split_shot(const Model& m, const Tab& root) {
    const Laid l = lay(root);
    const int W = std::max<int>(root.area.cols, 1), H = std::max<int>(root.area.rows, 1);
    // a grid of (codepoint, fg, bg, attr), then runs per row
    struct C {
        char32_t cp = U' ';
        std::uint32_t fg = proto::kDefaultColor, bg = proto::kDefaultColor;
        std::uint8_t attr = 0;
        std::uint8_t ul = 0;
        std::uint32_t ul_color = proto::kDefaultColor;
        std::string marks;       // what's drawn on cp (an accent)
        bool spacer = false;     // the right half of a wide glyph
    };
    std::vector<C> g(static_cast<std::size_t>(W * H));
    for (const auto& r : l.frames) {
        const auto it = m.tabs.find(r.buffer);
        if (it == m.tabs.end()) continue;
        const proto::ScreenShot ps = term::screen_shot(*it->second.term(), r.h, r.w);
        for (int y = 0; y < std::min<int>(r.h, static_cast<int>(ps.rows.size())); ++y) {
            int x = 0;
            for (const auto& run : ps.rows[static_cast<std::size_t>(y)]) {
                for (std::size_t i = 0; i < run.text.size();) {
                    const glyph::Glyph gl = glyph::next(run.text, i);  // (a cluster: the cells its screen gave it)
                    i += gl.len;
                    const int cw = gl.width;
                    if (cw <= 0) {  // a mark: on the cell before it
                        if (x > 0 && x <= r.w) {
                            auto& before = g[static_cast<std::size_t>((r.y + y) * W + r.x + x - 1)].marks;
                            toe::term::append_utf8(before, gl.cp);
                            before.append(gl.marks);
                        }
                        continue;
                    }
                    if (x + cw <= r.w) {
                        g[static_cast<std::size_t>((r.y + y) * W + r.x + x)] = {gl.cp, run.fg, run.bg, run.attr, run.ul, run.ul_color, std::string(gl.marks), false};
                        if (cw == 2) g[static_cast<std::size_t>((r.y + y) * W + r.x + x + 1)] = {U' ', run.fg, run.bg, run.attr, run.ul, run.ul_color, {}, true};
                    }
                    x += cw;
                }
            }
        }
    }
    for (const auto& b : l.borders)
        for (int k = 0; k < b.len; ++k) {
            const int x = b.vertical ? b.x : b.x + k, y = b.vertical ? b.y + k : b.y;
            if (x < 0 || x >= W || y < 0 || y >= H) continue;
            C c;
            c.cp = b.vertical ? U'│' : U'─';
            c.fg = 0x585b70;
            g[static_cast<std::size_t>(y * W + x)] = std::move(c);
        }
    proto::ScreenShot out;
    out.cols = static_cast<std::uint16_t>(W);
    for (int y = 0; y < H; ++y) {
        std::vector<proto::Run> runs;
        int end = W;
        while (end > 0 && g[static_cast<std::size_t>(y * W + end - 1)].cp == U' ' &&
               g[static_cast<std::size_t>(y * W + end - 1)].bg == proto::kDefaultColor)
            --end;
        for (int x = 0; x < end; ++x) {
            const C& cell = g[static_cast<std::size_t>(y * W + x)];
            if (runs.empty() || runs.back().fg != cell.fg || runs.back().bg != cell.bg || runs.back().attr != cell.attr ||
                runs.back().ul != cell.ul || runs.back().ul_color != cell.ul_color)
                runs.push_back({{}, cell.fg, cell.bg, cell.attr, {}, cell.ul, cell.ul_color});
            if (cell.spacer) continue;  // (printed with its left half)
            toe::term::append_utf8(runs.back().text, cell.cp);
            runs.back().text += cell.marks;
        }
        out.rows.push_back(std::move(runs));
    }
    while (!out.rows.empty() && out.rows.back().empty()) out.rows.pop_back();
    // the focused pane's cursor: the preview centres on where you're working
    if (const FrameRect* fr = rect_of(l, root.focus_frame))
        if (const auto it = m.tabs.find(fr->buffer); it != m.tabs.end()) {
            const auto cur = it->second.term()->screen.cursor();
            out.cursor = it->second.term()->screen.cursor_shown();
            out.cursor_row = static_cast<std::uint16_t>(fr->y + std::min<int>(cur.row.v, fr->h - 1));
            out.cursor_col = static_cast<std::uint16_t>(fr->x + std::min<int>(cur.col.v, fr->w - 1));
        }
    return out;
}

/// ⌃A w: each frame's key label, big, in the middle of it (the focused one
/// in the accent) -- kept over the frames' output until a key picks one.
std::string numbers_overlay(const Tab& root, const Client& c) {
    // A one-key label in the middle of each frame: big digits, then letters.
    // The accent block keeps the letter labels just as easy to spot as digits.
    const Laid l = lay(root);
    std::vector<std::uint32_t> order;
    leaf_ids(root.layout, 0, order);
    // five cells wide, three tall: half blocks, so each digit is a clean 5x6
    static constexpr const char* kDigits[10][3] = {
        {"█▀▀▀█", "█   █", "▀▀▀▀▀"}, {"  ▄█ ", "   █ ", "  ▀▀▀"}, {"▀▀▀▀█", "█▀▀▀▀", "▀▀▀▀▀"}, {"▀▀▀▀█", " ▀▀▀█", "▀▀▀▀▀"},
        {"█   █", "▀▀▀▀█", "    ▀"}, {"█▀▀▀▀", "▀▀▀▀█", "▀▀▀▀▀"}, {"█▀▀▀▀", "█▀▀▀█", "▀▀▀▀▀"}, {"▀▀▀▀█", "   █ ", "   ▀ "},
        {"█▀▀▀█", "█▀▀▀█", "▀▀▀▀▀"}, {"█▀▀▀█", "▀▀▀▀█", "▀▀▀▀▀"}};
    const auto rgb = [](std::uint32_t v, bool bg) {
        return std::string(bg ? "\x1b[48;2;" : "\x1b[38;2;") + std::to_string(v >> 16) + ";" + std::to_string((v >> 8) & 255) + ";" +
               std::to_string(v & 255) + "m";
    };
    const bool themed = c.look.accent != 0;
    std::string out;
    for (std::size_t k = 0; k < order.size() && k < 35; ++k) {
        const char32_t key = frame_key::label(static_cast<std::uint32_t>(k + 1));
        if (!key) continue;
        const FrameRect* r = rect_of(l, order[k]);
        if (!r || r->w < 9 || r->h < 5) continue;
        const bool lit = r->frame == root.focus_frame;
        const std::string fg = themed ? rgb(lit ? (c.look.on_accent ? c.look.on_accent : 0x1e1e2e) : c.look.accent, false) : (lit ? "\x1b[30m" : "\x1b[1;33m");
        const std::string bg = themed ? rgb(lit ? c.look.accent : c.look.rule, true) : (lit ? "\x1b[43m" : "\x1b[100m");
        const int cx = r->x + r->w / 2 - 5, cy = r->y + r->h / 2 - 2;
        for (int row = 0; row < 5; ++row) {
            at(out, cy + row, cx);
            out += "\x1b[0m" + bg + fg + "\x1b[1m";
            if (row == 0 || row == 4) out += "           ";
            else if (k < 9) out += "   " + std::string(kDigits[k + 1][row - 1]) + "   ";
            else if (row == 2) out += "     " + std::string(1, static_cast<char>(key)) + "     ";
            else out += "           ";
        }
        out += "\x1b[0m";
    }
    return out;
}

/// What a tab's screen keeps of the pictures its program sent (each screen, primary and alternate).
constexpr std::size_t kPictureBytes = 48u << 20;

/// The pictures one frame shows on this terminal, as they are now (what
/// changed since the last time: term/pictures.hpp).
std::string frame_pictures(Client& c, Tab& buffer, const FrameRect& r) {
    if (!c.pics.kitty || c.mirror.canvas) return {};  // (a mirror's: mirror_pictures)
    const term::PictureBox box{r.frame, buffer.id.v, r.x, r.y, r.w, r.h, crop_top(buffer, r.h)};
    return term::sync_pictures(c.pics, *buffer.term(), box) + term::prune_pictures(c.pics, *buffer.term(), buffer.id.v);
}

/// A terminal leaving a split tab (or repainting it whole) takes its
/// pictures off first: they're drawn over text, and nothing else clears them.
std::string pictures_off(Client& c) { return c.pics.kitty ? term::clear_pictures(c.pics) : std::string{}; }

/// The whole split tab, for a terminal that needs it all.
std::string composed(Model& m, Tab& root, Client& c) {
    const Laid l = lay(root);
    std::string out = "\x1b[?2026h\x1b[?25l\x1b[0m\x1b[H\x1b[2J" + pictures_off(c);
    c.frame_rows.clear();
    out += borders(root, l);
    out += titles(m, root, l, c);
    for (const auto& r : l.frames)
        if (Tab* p = find_tab(m, r.buffer)) {
            auto& had = c.frame_rows[r.frame];
            out += term::paint_region(*p->term(), r.x, r.y, r.w, r.h, &had.rows, crop_top(*p, r.h), false, &had.cells);
        }
    for (const auto& r : l.frames)
        if (Tab* p = find_tab(m, r.buffer)) out += frame_pictures(c, *p, r);
    Tab* f = focused(m, root);
    c.frame_modes.clear();
    if (const FrameRect* fr = rect_of(l, root.focus_frame)) {
        c.frame_modes = term::frame_modes(*f->term(), title_prefix(m, root));
        c.frame_cursor = term::frame_cursor(*f->term(), fr->x, fr->y - crop_top(*f, fr->h));
        out += c.frame_modes + c.frame_cursor;
    }
    out += "\x1b[?2026l";
    return out;
}

/// One pane printed something: just its changed rows, then the cursor
/// back where the focused pane has it.
std::string frame_update(Model& m, Tab& root, Tab& pane, Client& c) {
    const Laid l = lay(root);
    std::string body;
    bool any = false;
    for (const auto& r : l.frames)
        if (r.buffer == pane.id) {
            any = true;
            // (as wide as the tab, with no picture nor key label on it: what scrolled is shifted there)
            const bool shift = r.x == 0 && r.w == root.area.cols && !c.numbers_on && !c.pics.placed.contains(r.frame);
            auto& had = c.frame_rows[r.frame];
            body += term::paint_region(*pane.term(), r.x, r.y, r.w, r.h, &had.rows, crop_top(pane, r.h), shift, &had.cells);
            body += frame_pictures(c, pane, r);
        }
    // (a picture sent anew drops the terminal's placements of it in every frame showing this buffer: those that went before get theirs back)
    for (const auto& r : l.frames)
        if (r.buffer == pane.id) body += frame_pictures(c, pane, r);
    if (!any) return {};  // hidden (another pane is zoomed)
    // a title changes with what runs in it (a command starts, ends): only then
    body += titles(m, root, l, c);
    Tab* f = focused(m, root);
    const FrameRect* fr = rect_of(l, root.focus_frame);
    if (body.empty() && f != &pane) return {};
    std::string modes, cursor;
    if (fr) {
        modes = term::frame_modes(*f->term(), title_prefix(m, root));
        cursor = term::frame_cursor(*f->term(), fr->x, fr->y - crop_top(*f, fr->h));
    }
    if (body.empty() && modes == c.frame_modes && cursor == c.frame_cursor) return {};
    if (c.numbers_on && !body.empty()) body += numbers_overlay(root, c);  // (picking a frame: its key label stays over the output)
    std::string out = "\x1b[?2026h\x1b[?25l" + body;
    if (modes != c.frame_modes) out += modes;
    out += cursor;
    c.frame_modes = std::move(modes);
    c.frame_cursor = std::move(cursor);
    out += "\x1b[?2026l";
    return out;
}

// ── tabs and the terminals showing them ───────────────────────────────────

/// The tab takes `size`. Viewers of that size keep passthrough (their
/// terminal reflowed natively, just like the program's view did); the rest
/// become mirrors until they're the active one again.
void resize_tab(Model& m, Tab& t, proto::Size size, Fx& fx) {
    if (is_split(t)) {  // the frames share the new space
        if (size.cols < 2 || size.rows < 2 || t.area == size) return;
        t.area = size;
        apply_layout(m, t, fx);
        each_viewer(m, t.id, [&](Client& c) {
            c.synced = false;
            c.dirty = true;
        });
        return;
    }
    buffer_resized(m, *shown_of(m, t), size, fx);  // (its own, or the buffer its one frame shows)
}

/// Bring a client's terminal in line with a tab: history into native
/// scrollback, then the screen, the modes and the cursor. `switched`: the
/// terminal was showing another tab (or nothing) until now.
/// How terminal `c` shows tab `t` (the one rule: proto::shows_fullscreen).
bool fullscreen_now(const Client& c, const Tab& t) { return proto::shows_fullscreen(c.mode_fullscreen, is_split(t)); }

/// Terminal `c` is about to stop showing tab `t` inline (it goes fullscreen
/// -- the tab gets frames, the Mode setting -- or shows another tab, or its
/// frame another buffer): its inline screen keeps showing that buffer as it
/// is now until something else is painted there. Noted, so coming back
/// inline sends only the rest (resync). By buffer: the scrollback is theirs.
void leaving_inline(Model& m, Client& c, Tab& t) {
    if (fullscreen_now(c, t)) return;  // (it isn't inline now)
    Tab& b = *shown_of(m, t);
    c.left_inline = b.id;
    // what its scrollback has of the buffer, for coming back (a mirror's:
    // what it had when it stopped following, noted then)
    if ((c.synced && c.primary_valid) || !c.shown.contains(b.id.v)) note_shown(c, b);
}

/// A tab as the bar names it: its place in its window, then its label ("2 build").
std::string tab_ref(const Model& m, const Tab& t) {
    std::string num;
    if (const auto it = m.windows.find(t.window); it != m.windows.end())
        if (const auto p = std::ranges::find(it->second.tabs, t.id); p != it->second.tabs.end())
            num = std::to_string(p - it->second.tabs.begin() + 1) + " ";
    return num + label_of(t);
}

/// The line a tab switch writes into an inline terminal, above the tab it
/// switched to -- it stays in your scrollback, so it says where you were,
/// and why the switch happened (c.why, in brackets):
///   ── ⚡ work › 2 build ─ ~/src/zero (from 1 api) ─────────── 21:04 ──
/// in the client's zero theme (Look), or the terminal's own colours.
std::string divider(const Model& m, const Client& c, const Tab& t) {
    const auto width = [](std::string_view s) {
        int w = 0;
        for (std::size_t i = 0; i < s.size();) {
            const auto b = static_cast<unsigned char>(s[i]);
            const std::size_t n = b < 0x80 ? 1 : b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : 2;
            char32_t cp = n == 1 ? b : static_cast<char32_t>(b & (0x7F >> n));
            for (std::size_t k = 1; k < n && i + k < s.size(); ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
            w += std::max(0, toe::term::codepoint_width(cp));
            i += n;
        }
        return w;
    };
    const auto rgb = [](std::uint32_t c, bool bg) {
        return std::string(bg ? "\x1b[48;2;" : "\x1b[38;2;") + std::to_string(c >> 16) + ";" + std::to_string((c >> 8) & 255) + ";" +
               std::to_string(c & 255) + "m";
    };
    const bool themed = c.look.accent != 0;
    const std::string rule = themed ? rgb(c.look.rule, false) : "\x1b[2m";
    const std::string dim = themed ? rgb(c.look.dim, false) : "\x1b[2m";
    const std::string chip = themed ? "\x1b[1m" + rgb(c.look.accent, true) + rgb(c.look.on_accent, false) : "\x1b[1;7m";
    // where: the window, the tab's place in it and its name; then its folder
    std::string name = label_of(t), win, num;
    if (const auto it = m.windows.find(t.window); it != m.windows.end()) {
        win = it->second.name;
        const auto& tabs = it->second.tabs;
        if (const auto p = std::ranges::find(tabs, t.id); p != tabs.end()) num = std::to_string(p - tabs.begin() + 1) + " ";
    }
    const std::string title = " ⚡ " + (win.empty() || win == name ? "" : win + " › ") + num + name + " ";
    std::string folder = tab_cwd(t);
    folder = paths::tilde(std::move(folder));
    if (folder == name || folder.empty()) folder.clear();
    const int cols = std::max<int>(c.size.cols, 40) - 1;  // (not the last column: the erase after it would take it)
    int left = cols - 2 - width(title);               // "──" chip
    // the folder and the reason; no room for both: the reason stays (it's
    // what a divider in the middle of your scrollback has to explain)
    const std::string why = c.why.empty() ? "" : "(" + c.why + ")";
    const auto fits = [&](const std::string& s) { return width(s) + 14 <= left; };
    std::string mid;
    if (!folder.empty() && !why.empty() && fits(" " + folder + " " + why + " ")) mid = " " + folder + " " + why + " ";
    else if (!why.empty() && fits(" " + why + " ")) mid = " " + why + " ";
    else if (!folder.empty() && fits(" " + folder + " ")) mid = " " + folder + " ";
    left -= width(mid) + 1;  // "─" mid
    // With a theme: the chip in the accent's sheen (accent -> accent2, a cell
    // at a time) and the rule after it glowing out of it, fading into the
    // rule colour -- so a switch reads as a mark in your scrollback, not a line.
    const auto lerp = [](std::uint32_t a, std::uint32_t b, float t) {
        const auto ch = [&](int sh) {
            const float x = static_cast<float>((a >> sh) & 255) * (1.f - t) + static_cast<float>((b >> sh) & 255) * t;
            return static_cast<std::uint32_t>(x + 0.5f) << sh;
        };
        return ch(16) | ch(8) | ch(0);
    };
    std::string chip_s = chip + title;
    if (themed && c.look.accent2 != 0) {
        chip_s = "\x1b[1m" + rgb(c.look.on_accent, false);
        const int n = width(title);
        int i = 0;
        for (std::size_t k = 0; k < title.size();) {
            const auto u = static_cast<unsigned char>(title[k]);
            const std::size_t len = u < 0x80 ? 1 : u < 0xe0 ? 2 : u < 0xf0 ? 3 : 4;
            chip_s += rgb(lerp(c.look.accent, c.look.accent2, n > 1 ? static_cast<float>(i) / static_cast<float>(n - 1) : 0.f), true);
            chip_s += title.substr(k, len);
            k += len;
            ++i;
        }
    }
    std::string glow = rule + "─";  // between the chip and the folder
    std::string fill;
    const int nfill = std::max(left, 1);
    if (themed) {
        const std::uint32_t from = c.look.accent2 ? c.look.accent2 : c.look.accent;
        glow = rgb(lerp(from, c.look.rule, 0.f), false) + "─";
        const int fade = std::min(nfill, 24);  // the glow dies out over this many cells
        for (int k = 0; k < nfill; ++k) {
            const float start = mid.empty() ? 0.f : 0.35f;  // (past the folder: already dimmer)
            if (k <= fade) fill += rgb(lerp(from, c.look.rule, start + (1.f - start) * static_cast<float>(k + 1) / static_cast<float>(fade + 1)), false);
            fill += "─";
        }
    } else {
        for (int k = 0; k < nfill; ++k) fill += "─";
    }
    return rule + "──" + "\x1b[0m" + chip_s + "\x1b[0m" + glow + "\x1b[0m" + dim + mid + "\x1b[0m" + rule + fill + "\x1b[0m";
}

void resync(Model& m, Client& c, Tab& t, bool clear, Fx& fx, bool switched = false) {
    c.mirror = {};  // (in step from here)
    c.rejoin = false;
    // what the terminal shows of the tab: its one frame's shell, else --
    // several frames -- the server composes them
    Tab& b = *shown_of(m, t);
    if (!is_split(t)) fx.output(c, pictures_off(c));  // (a split tab's pictures don't follow it out)
    if (c.resume_exact && !is_split(t)) {
        // Back after an upgrade: the terminal shows the tab already, byte for
        // byte, its scrollback too. Paint its rows where they are (nothing
        // streamed, no divider, no second copy of anything) and carry on.
        c.resume_exact = false;
        c.filter->reset();
        c.filter->set_title_prefix(title_prefix(m, t));
        c.fresh_tab = {};
        term::SnapshotOptions o{.title_prefix = title_prefix(m, t)};
        o.repaint = true;
        o.repaint_from = c.mode_fullscreen ? 0 : c.keep_rows;
        if (c.mode_fullscreen) o.clear_scrollback = false;
        fx.output(c, term::render_full(*b.term(), o));
        c.synced = true;
        c.dirty = false;
        c.primary_valid = true;
        c.why.clear();
        if (!c.mode_fullscreen) c.inline_buffer = b.id;
        return;
    }
    c.resume_exact = false;
    if (is_split(t)) {
        c.filter->reset();
        fx.output(c, composed(m, t, c));
        c.synced = true;
        c.dirty = false;
        c.primary_valid = true;
        return;
    }
    const std::string tp = title_prefix(m, t);
    c.filter->reset();
    c.filter->set_title_prefix(tp);
    // fullscreen: the screen is all there is to send (the server keeps the
    // history, zero scrolls it); inline: history streams into your scrollback
    // -- the shell's: the terminal's scrollback is about shells, so what it
    // already has of one (shown before) is never streamed twice
    term::SnapshotOptions o{.history = c.mode_fullscreen ? 1u : c.history, .title_prefix = tp};
    // Inline: the newest ~2 MB at most, whatever was asked -- a terminal parses
    // every byte before it shows the tab, and a full-screen program's history
    // can be tens of megabytes. (`--history N` and a reconnect's 200 rows
    // limit it further, in rows.)
    if (!c.mode_fullscreen) o.max_bytes = kReplayBytes;
    if (c.mode_fullscreen) {
        // fullscreen: zero's own alternate screen, nothing of yours to keep
        o.clear_scrollback = clear;
    } else if (c.fresh_tab == b.id) {
        // inline, a tab started at this terminal's cursor: it shows it already
        o.in_place = true;
    } else if (c.left_inline == b.id && !b.term()->screen.on_alt_screen()) {
        // inline again after fullscreen (frames joined, the Mode setting): the
        // screen still shows the buffer as it was then -- carry on from there,
        // and what came meanwhile goes into your scrollback, after what it has
        o.from_abs = std::max<std::int64_t>(0, shown_from(c, b));
        if (c.history) o.from_abs = std::max<std::int64_t>(o.from_abs, term::live_top(*b.term()) - c.history);
        o.resume = true;
    } else if (switched || c.left_inline) {
        // inline, another tab (or this tab's frame on another shell): the
        // terminal's scrollback is yours -- nothing is wiped. Under a divider
        // comes what this terminal hasn't seen of the buffer: from where it
        // left it (and all that came since), or all of it.
        o.from_abs = shown_from(c, b);
        o.divider = divider(m, c, t);
    } else if (!b.term()->screen.on_alt_screen() && c.inline_buffer == b.id && c.shown.contains(b.id.v)) {
        // inline, a mirror of the tab until now (another terminal had the
        // size): its screen shows what was painted there, its scrollback has
        // the tab up to where it stopped following. From that row on, over
        // the screen: what came meanwhile scrolls up into its scrollback, once.
        o.from_abs = std::max<std::int64_t>(0, shown_from(c, b));
        o.resume = true;
    } else if (clear && (c.primary_valid || (b.term()->screen.on_alt_screen() && c.inline_buffer == b.id))) {
        // inline, the same again (a resize, coming back to life, a full-screen
        // program another terminal had): paint it where it is -- streaming it
        // would put a second copy in your scrollback
        o.repaint = true;
    }
    c.fresh_tab = {};
    c.why.clear();  // (said, or not needed: this one is spent)
    if (!c.mode_fullscreen) c.left_inline = {};  // the inline screen shows this buffer, as it is now
    c.inline_buffer = b.id;
    fx.output(c, term::render_full(*b.term(), o));
    c.synced = true;
    c.dirty = false;
    c.primary_valid = !b.term()->screen.on_alt_screen();
    if (c.primary_valid) forget_shown(c, b);  // (in step with it: nothing to remember until it stops)
}

/// The pictures of a split tab's frames, on a terminal that shows a part of
/// it: each frame's, cut to what of it is on the terminal.
std::string mirror_pictures(Model& m, Client& c, Tab& root, term::View at) {
    std::string out;
    if (!c.pics.kitty) return out;
    const Laid l = lay(root);
    // (twice: a picture sent anew drops its placements in the frames before it)
    for (int pass = 0; pass < 2; ++pass)
        for (const auto& r : l.frames) {
            Tab* p = find_tab(m, r.buffer);
            if (!p) continue;
            const int above = std::max(0, at.top - r.y), before = std::max(0, at.left - r.x);  // (its rows over the terminal's first, its columns left of it)
            const int x = std::max(0, r.x - at.left), y = std::max(0, r.y - at.top);
            const term::PictureBox box{r.frame, p->id.v, x, y, std::min(r.w - before, c.size.cols - x), std::min(r.h - above, c.size.rows - y),
                                       crop_top(*p, r.h) + above, before};
            out += term::sync_pictures(c.pics, *p->term(), box) + term::prune_pictures(c.pics, *p->term(), p->id.v);
        }
    return out;
}

/// The most often a mirror is sent a picture while output keeps coming.
constexpr std::int64_t kMirrorMs = 33;

/// How long the cursor is outside what a smaller terminal shows before that
/// goes after it: a program that draws all over the screen comes back sooner.
constexpr std::int64_t kAwayMs = 100;
/// The longest a mirror waits for a program to end a frame it began (DEC 2026).
constexpr std::int64_t kHalfDrawnMs = 150;

/// The part of tab `t` mirror `c` shows, after the cursor. At once where output
/// and typing go -- down, and on past the edge, on the primary screen --; else
/// when it stays there.
void follow_cursor(Model& m, Client& c, Tab& t, std::int64_t now) {
    const Tab& b = is_split(t) ? *focused(m, t) : *shown_of(m, t);
    const auto& s = b.term()->screen;
    int row = s.cursor().row.v, col = s.cursor().col.v;
    if (is_split(t)) {
        const Laid l = lay(t);
        if (const FrameRect* r = rect_of(l, t.focus_frame)) row += r->y - crop_top(b, r->h), col += r->x;
    }
    auto& mi = c.mirror;
    const term::View want = term::view_with(mi.view, c.size, tab_size(m, t), row, col);
    const bool onward = !s.on_alt_screen() && (row >= mi.view.top + c.size.rows || (row >= mi.view.top && col >= mi.view.left + c.size.cols));
    if (want == mi.view) {
        mi.away_ms = 0;
    } else if (!mi.placed || onward || (mi.away_ms && now - mi.away_ms >= kAwayMs)) {
        mi.view = want;
        mi.away_ms = 0;
    } else if (mi.away_ms == 0 || now < mi.away_ms) {
        mi.away_ms = now;
    }
    mi.placed = true;
}

/// Terminal `c` only looks on: the tab as it is now, on its screen -- the rows
/// that changed since the last one it was sent.
void paint_mirror(Model& m, Client& c, Tab& t, std::int64_t now, Fx& fx) {
    const bool split = is_split(t);
    if (split && c.size == t.area) return resync(m, c, t, true, fx);  // (composed at its size: in step, as the one in use)
    c.dirty = false;
    if (c.mirror.of != t.id || split != (c.mirror.canvas != nullptr)) c.mirror = {};
    c.mirror.of = t.id;
    c.mirror.at_ms = now;
    c.mirror.held_ms = 0;
    follow_cursor(m, c, t, now);
    c.dirty = c.mirror.away_ms != 0;  // (looked at again: does it stay there?)
    std::string out;
    if (split) {
        // Its frames, laid out for a terminal of another size: composed on a
        // screen of that size, and shown from there as any tab is.
        auto& canvas = c.mirror.canvas;
        const auto feed = [&](const std::string& bytes) { (void)toe::term::feed_output(*canvas, bytes); };
        if (!canvas || canvas->screen.size() != toe::Extent{t.area.cols, t.area.rows}) {
            toe::term::Config cfg;
            cfg.scrollback_lines = 0;
            canvas = std::make_shared<toe::term::Model>(cfg, toe::Extent{t.area.cols, t.area.rows});
            c.mirror.rows.clear();
            out += pictures_off(c);
            feed(composed(m, t, c));
        } else {
            for (const TabId b : frames_of(t))
                if (Tab* p = find_tab(m, b)) feed(frame_update(m, t, *p, c));
        }
        // (the pictures first: the cursor ends where the text leaves it)
        out = "\x1b[?2026h" + out + mirror_pictures(m, c, t, c.mirror.view);
        out += term::render_viewport(*canvas, c.size, c.mirror.view, &c.mirror.rows, c.pics.placed.empty(), &c.mirror.cells);
    } else {
        out += pictures_off(c);
        out += term::render_viewport(*shown_of(m, t)->term(), c.size, c.mirror.view, &c.mirror.rows, c.mode_fullscreen, &c.mirror.cells);
    }
    fx.output(c, std::move(out));
}

/// Show `t` in terminal `c`.

/// Tell terminal `c` which tab it shows now, and its shape.
void attached(Client& c, const Tab& t, std::string window_name, Fx& fx) {
    c.told_split = is_split(t);
    c.told_buffer = c.told_split ? TabId{} : t.layout.size() == 1 && t.layout.front().buffer ? t.layout.front().buffer : t.id;
    fx.send(c, proto::Attached{t.window.v, std::move(window_name), t.id.v, c.told_split, std::exchange(c.own, false)});
    c.live_ask = true;
}

/// Does terminal `c` scroll tab `t` together with the others (the Live view setting)?
bool scrolls_along(const Client& c, const Tab& t) { return c.live_view && c.attach_mode && c.tab == t.id && fullscreen_now(c, t); }

/// Frame `r` of tab `t` as terminal `c` has it: one of another size than the
/// tab shows a part of it (its mirror's view). None of it there: no rows.
FrameRect frame_on(Model& m, const Client& c, Tab& t, FrameRect r) {
    if (c.tab != t.id || c.size == tab_size(m, t)) return r;
    const term::View at = c.mirror.view;
    const int x0 = std::max(r.x - at.left, 0), y0 = std::max(r.y - at.top, 0);
    const int x1 = std::min<int>(r.x + r.w - at.left, c.size.cols), y1 = std::min<int>(r.y + r.h - at.top, c.size.rows);
    r.x = x0, r.y = y0, r.w = std::max(x1 - x0, 0), r.h = r.w > 0 ? std::max(y1 - y0, 0) : 0;
    return r;
}

/// The rows terminal `c` reads buffer `b` in, in tab `t`: its frame's, or all it has (0: it doesn't show it).
int reading_rows(Model& m, const Client& c, Tab& t, const Tab& b) {
    if (!is_split(t)) return std::max<int>(c.size.rows, 1);
    for (const auto& r : lay(t).frames)
        if (r.buffer == b.id) return frame_on(m, c, t, r).h;
    return 0;
}

/// Terminal `c` reads `b` from `up` rows up now, because another one does.
void follow_to(Model& m, Client& c, Tab& t, Tab& b, std::int64_t up, Fx& fx) {
    const int rows = reading_rows(m, c, t, b);
    if (rows <= 0) return;
    const std::int64_t base = term::history_base(*b.term(), rows);
    up = std::min(up, base);
    if (up <= 0) return;
    std::uint64_t told = 1ull << 40;
    if (const auto rd = c.readings.find(b.id.v); rd != c.readings.end())  // (its count goes on: a selection stays on its text)
        told = rd->second.told + static_cast<std::uint64_t>(reading_up(c, rd->second, b, base) - rd->second.up);
    note_reading(c, b, base, up, told, rows);
    fx.send(c, proto::Follow{t.id.v, b.id.v, static_cast<std::int32_t>(up), told});
}

/// Terminals that came to a tab others read (or that this one did, before): there too.
void tell_places(Model& m, std::int64_t now, Fx& fx) {
    for (auto& [_, c] : m.clients) {
        if (!c.live_ask || c.dirty) continue;  // (the tab's screen first)
        c.live_ask = false;
        Tab* t = find_tab(m, c.tab);
        if (!t || !scrolls_along(c, *t)) continue;
        const auto tell = [&](Tab* b) {
            const auto by = b ? m.clients.find(b->live_by) : m.clients.end();
            if (by == m.clients.end() || !by->second.live_view) return;
            const std::int64_t base = term::history_base(*b->term(), reading_rows(m, by->second, *t, *b));
            if (!settle_reading(by->second, *b, base, now)) {
                c.live_ask = true;  // (being printed anew: the next tick)
                return;
            }
            if (const auto rd = by->second.readings.find(b->id.v); rd != by->second.readings.end())
                follow_to(m, c, *t, *b, reading_up(by->second, rd->second, *b, base), fx);
        };
        if (!is_split(*t)) tell(shown_of(m, *t));
        else
            for (const auto& r : lay(*t).frames) tell(find_tab(m, r.buffer));
    }
}

/// Tell each terminal whether the tab it shows has its size (Sizing), when
/// that changed: the bar says so, and offers to fit it.
void tell_sizing(Model& m, Fx& fx) {
    for (auto& [_, c] : m.clients) {
        if (!c.attach_mode || !c.hello) continue;
        const Tab* t = find_tab(m, c.tab);
        if (!t) continue;
        proto::Sizing s;
        s.tab = t->id.v;
        s.size = tab_size(m, *t);
        s.here = s.size == c.size;
        s.others = static_cast<std::uint8_t>(std::min<std::uint32_t>(clients_of(m, c.window) - 1, 255));
        if (s == c.told_sizing) continue;
        c.told_sizing = s;
        fx.send(c, s);
    }
}

/// Start window `wid`'s shells that a restore left waiting (spawn_later): a
/// terminal is about to show it -- they start before a key can reach them.
void spawn_window(Model& m, WindowId wid, Fx& fx) {
    for (auto it = m.spawn_later.begin(); it != m.spawn_later.end();) {
        const Tab* t = find_tab(m, it->first);
        if (t && t->window != wid) {
            ++it;
            continue;
        }
        if (t) {
            it->second.size = t->size;  // (as it is now: a terminal may have sized it since)
            fx.cmds.emplace_back(Spawn{it->first, std::move(it->second)});
        }
        it = m.spawn_later.erase(it);
    }
}

void show(Model& m, Client& c, Tab& t, bool clear, Fx& fx) {
    if (!m.spawn_later.empty()) spawn_window(m, t.window, fx);
    const bool switched = c.tab != t.id;
    if (switched && c.why.empty()) {  // (no reason given: where it came from says it)
        const Tab* old = find_tab(m, c.tab);
        if (!old) c.why = "resumed";
        else if (old->window != t.window) c.why = "from window " + (find_window(m, old->window) ? find_window(m, old->window)->name : std::string{"?"});
        else c.why = "from " + tab_ref(m, *old);
    }
    if (switched)
        if (Tab* old = find_tab(m, c.tab)) {  // its last words (a prompt) aren't news: see PtyData
            old->left_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::system_clock::now().time_since_epoch()).count();
            // what this terminal has of it, in its scrollback (a mirror's: what it had)
            if (Tab& ob = *shown_of(m, *old); (c.synced && c.primary_valid) || !c.shown.contains(ob.id.v)) note_shown(c, ob);
            leaving_inline(m, c, *old);  // (an inline tab: the screen shows it until another tab is painted inline)
        }
    c.window = t.window;
    c.tab = t.id;
    c.wants_size = false;
    t.unseen_ms = 0;
    t.used = ++m.clock;
    t.bell = false;
    t.done = 0;
    Window* w = find_window(m, t.window);
    if (w) note_place(m, *w, c.place);
    // The terminal in use is in charge of the size; another one looking
    // along mirrors the tab as it is (and takes it the moment it's used).
    // With none in use (it left), the tab keeps the size it was used at.
    const Client* u = in_use(m, t);
    const bool sizes = u == &c || (is_split(t) && t.area.cols < 2);
    if (sizes) resize_tab(m, t, c.size, fx);
    attached(c, t, w ? w->name : std::string{}, fx);
    if (sizes || c.size == tab_size(m, t)) {
        resync(m, c, t, clear, fx, switched);
    } else {
        c.synced = false;
        c.dirty = true;
    }
}

/// How long a terminal that's following along waits for another terminal's
/// tab switches to settle before it shows the last one (with one divider).
constexpr std::int64_t kFollowMs = 700;

std::int64_t wall_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

/// Window `w` now shows tab `t`: the terminals that were on its tab follow (one
/// that went to another by itself stays there).
/// `by`: the terminal that asked -- the others are following along: inline, or
/// being typed in, they wait for the switches to settle (kFollowMs) and show only where
/// they ended, under one divider. `why`: the reason (empty: where each came from).
void select_tab(Model& m, Window& w, Tab& t, Fx& fx, const Client* by = nullptr, std::string_view why = {}) {
    const TabId was = w.active;
    if (w.active != t.id) {
        w.previous = w.active;
        w.active = t.id;
    }
    w.used = ++m.clock;
    // the terminal in use first: it sizes the tab, the others follow at that size
    std::vector<Client*> order;
    each_client_of(m, w.id, [&](Client& c) { order.push_back(&c); });
    std::ranges::stable_sort(order, [](const Client* a, const Client* b) { return a->input_ms > b->input_ms; });
    for (Client* cp : order) {
        Client& c = *cp;
        if (by != &c && c.tab != was && !c.follow && find_tab(m, c.tab)) continue;
        if (by && by != &c && (!c.mode_fullscreen || by->input_ms - c.input_ms < kFollowMs)) {
            if (c.tab == t.id) {  // back where it is: nothing happened, here
                c.follow = {};
                c.follow_n = 0;
            } else {
                c.follow = t.id;
                ++c.follow_n;
                c.follow_at = wall_ms();
            }
            continue;
        }
        c.follow = {};
        c.follow_n = 0;
        if (c.tab == t.id) continue;
        if (by && by != &c) c.why = why.empty() ? "switched in another terminal" : std::string(why) + " in another terminal";
        else c.why = why;
        show(m, c, t, true, fx);
    }
    m.dirty = m.layout_dirty = true;
}

/// Terminal `c` was following another's tab switches: show where they ended.
void settle_follow(Model& m, Client& c, Fx& fx) {
    const int n = std::exchange(c.follow_n, 0);
    Tab* t = find_tab(m, std::exchange(c.follow, {}));
    Window* w = c.window ? find_window(m, c.window) : nullptr;
    if (!w) return;
    if (!t || t->window != w->id) t = find_tab(m, w->active);  // (that tab went meanwhile: where the window is)
    if (!t || t->id == c.tab) return;
    c.why = n > 1 ? "switched " + std::to_string(n) + " times in another terminal" : "switched in another terminal";
    show(m, c, *t, true, fx);
}

/// Tab `t` printed (or changed shape): its saved output is older than it --
/// queued, painted again a slice at a time (SaveSlice).
void mark_stale(Model& m, Tab& t) {
    ++t.out_gen;
    if (t.save_queued) return;
    t.save_queued = true;
    m.stale.push_back(t.id);
}

void tell_colors(Tab& t, const proto::Colors& c, Fx& fx);  // (below, with make_active)

Tab& create_tab(Model& m, Window& w, proto::Size size, std::string cwd, std::vector<std::string> command,
                const Client& who, std::int64_t now, Fx& fx, bool listed = true, const Server::Adopted* live = nullptr);

/// The tab count changed: the history each tab keeps follows (shrinking
/// first; done a few tabs a tick, on Tick).
void retarget_history(Model& m) {
    const std::size_t cap = history_cap_for(m.tabs.size());
    m.history_cap = cap;
    m.history_for = m.tabs.size();
    m.recap_pending = 0;
    for (const auto& [_, t] : m.tabs) m.recap_pending += t.history_cap != cap;
}

/// A few tabs' history re-capped to the budget, the biggest change first.
void recap_some(Model& m) {
    if (m.recap_pending <= 0) return;
    for (int k = 0; k < kRecapPerTick && m.recap_pending > 0; ++k) {
        Tab* worst = nullptr;
        std::size_t gap = 0;
        for (auto& [_, t] : m.tabs) {
            if (t.history_cap == m.history_cap) continue;
            const std::size_t g = t.history_cap > m.history_cap ? (t.history_cap - m.history_cap) * 2 : m.history_cap - t.history_cap;  // (shrinks first)
            if (g > gap) gap = g, worst = &t;
        }
        if (!worst) {
            m.recap_pending = 0;
            return;
        }
        // (through toe: a smaller cap drops the oldest rows, and the commands'
        // rows, counted from the oldest one, move up by as many)
        toe::term::set_max_history(*worst->term(), m.history_cap);
        worst->history_cap = m.history_cap;
        mark_stale(m, *worst);
        --m.recap_pending;
    }
}

// ── the clipboard ─────────────────────────────────────────────────────────

/// Bytes from a terminal (or refusing for one), to the program in tab `t`.
void answer(TabId t, std::string bytes, Fx& fx) {
    if (!bytes.empty()) fx.cmds.emplace_back(ToPty{t, std::move(bytes)});
}

/// No terminal can say: the program is told, not left waiting.
void refuse_clip(const Model::ClipAsked& a, std::string_view stored, Fx& fx) {
    if (a.kitty) answer(a.tab, toe::term::osc5522_status(a.read ? "read" : "write", "EPERM", a.id), fx);
    else answer(a.tab, toe::term::osc52_reply(a.targets, stored, a.bel), fx);
}

/// A program in `t` reads the clipboard: the terminal in use on its window is asked.
void ask_clip(Model& m, const Tab& t, toe::ClipboardRead r, Fx& fx) {
    const auto& own = t.term_->selections;
    std::string stored;
    for (const char k : r.targets)
        if (const auto it = own.find(k); it != own.end()) {
            stored = it->second;
            break;
        }
    Model::ClipAsked a{t.id, {}, r.kitty, true, r.bel, std::move(r.id), r.targets};
    const Client* c = clip_of(m, t);
    // (a program that asks and asks: the terminal hears a few of it at a time)
    const auto waiting = std::ranges::count_if(m.clip_asked, [&](const auto& kv) { return kv.second.tab == t.id; });
    if (!c || waiting >= 16) return refuse_clip(a, stored, fx);
    a.client = c->id;
    const std::uint32_t id = m.next_clip++;
    m.clip_asked.emplace(id, std::move(a));
    fx.send(*c, proto::ClipAsk{id, r.kitty, r.primary, std::move(r.targets), std::move(r.mimes), std::move(r.pw), std::move(r.name), std::move(stored)});
}

/// ...or puts something there, every type at once.
void put_clip(Model& m, const Tab& t, toe::ClipboardWrite w, Fx& fx) {
    Model::ClipAsked a{t.id, {}, true, false, false, std::move(w.id), {}};
    std::size_t bytes = 0;
    for (const auto& [mime, data] : w.items) bytes += mime.size() + data.size();
    const Client* c = clip_of(m, t);
    if (!c) return refuse_clip(a, {}, fx);
    if (bytes > (60u << 20)) return answer(t.id, toe::term::osc5522_status("write", "EFBIG", a.id), fx);  // (more than a frame carries)
    a.client = c->id;
    proto::ClipPut put;
    put.id = m.next_clip++;
    put.primary = w.primary;
    for (auto& [mime, data] : w.items) put.items.push_back({std::move(mime), std::move(data)});
    for (auto& [alias, mime] : w.aliases) put.aliases.push_back({std::move(alias), std::move(mime)});
    put.pw = std::move(w.pw);
    put.name = std::move(w.name);
    m.clip_asked.emplace(put.id, std::move(a));
    fx.send(*c, put);
}

/// An OSC 5522 packet with the program's own id in place of ours ("": none).
std::string with_clip_id(std::string_view packet, std::string_view id) {
    const auto head = packet.substr(0, packet.find_first_of(";\a\x1b", 7));  // (ESC ] 5522 ; metadata)
    std::string out(head);
    if (const auto k = head.find(":id="); k != head.npos) {
        out.resize(k);
        if (const auto end = head.find(':', k + 1); end != head.npos) out += head.substr(end);
    }
    if (!id.empty()) out += ":id=" + std::string(id);
    out += packet.substr(head.size());
    return out;
}

// ── where you sit ─────────────────────────────────────────────────────────

/// Every tab's $COLORTERM, whatever terminal it's used from: programs read it
/// once, as they start, and the terminal changes under them (the desk, ssh, a
/// phone; two at once). A terminal with fewer colours is drawn the nearest of
/// its own by its client (ui::nearest_colors).
constexpr std::string_view kColorterm = "truecolor";

/// What a shell is told of the terminal with `env`. (COLORTERM too: one
/// started by an older zero may be without it.)
std::string session_of(std::vector<std::string> env, std::set<std::string>& told) {
    env.push_back("COLORTERM=" + std::string(kColorterm));
    return sys::session_script(env, told);
}

/// A new shell's environment: `env`, the terminal's it is for, and what its
/// hook needs to be told later that you moved to another (sit_at).
void dress(const Model& m, sys::SpawnSpec& spec, const std::shared_ptr<const std::vector<std::string>>& env) {
    if (!env || env->empty() || !spec.base.empty()) return;
    spec.base = *env;
    if (m.session_path.empty()) return;
    auto names = m.session_names;
    spec.env.push_back("ZERO_SESSION=" + m.session_path);
    spec.env.push_back("ZERO_SESSION_BASE=" + session_of(*env, names));
}

/// Terminal `c` is the one you sit at now: running shells are told what
/// changed with it (its display, its login session), by a file they look at.
void sit_at(Model& m, const Client& c, Fx& fx) {
    if (m.session_path.empty() || !c.env || c.env->empty() || m.session_from == c.id) return;
    m.session_from = c.id;
    std::string script = session_of(*c.env, m.session_names);
    if (script == m.session_told) return;
    m.session_told = std::move(script);
    fx.cmds.emplace_back(WriteFile{m.session_path, sys::session_file(m.session_told)});
}

Tab& create_tab(Model& m, Window& w, proto::Size size, std::string cwd, std::vector<std::string> command,
                const Client& who, std::int64_t now, Fx& fx, bool listed, const Server::Adopted* live) {
    const TabId id{m.next_tab++};
    if (size.cols < 2 || size.rows < 2 || size.cols > kMaxCols || size.rows > kMaxRows) size = {80, 24};  // (a damaged save can't ask for a 65535² screen)
    toe::term::Config cfg;
    m.history_cap = history_cap_for(m.tabs.size() + 1);
    cfg.scrollback_lines = static_cast<int>(m.history_cap);
    // The tab's size is the attached terminal's; a program can't resize the
    // user's window from inside a multiplexer.
    cfg.allow_resize_requests = false;
    cfg.clipboard_host = true;  // (its clipboard is the terminal's in use: ask_clip)
    Tab t;
    t.id = id;
    t.window = w.id;
    t.term_ = std::make_shared<toe::term::Model>(cfg, toe::Extent{size.cols, size.rows});
    t.term()->title.clear();  // toe's default title is "toe"; ours is the program's, or nothing
    if (who.colors.fg != proto::kNoRgb) tell_colors(t, who.colors, fx);  // (before its program can ask)
    t.cwd = cwd;
    t.size = size;
    t.created_ms = t.active_ms = now;
    t.used = ++m.clock;

    sys::SpawnSpec spec;
    t.command = command;
    t.term_name = who.term;
    spec.argv = std::move(command);
    spec.cwd = std::move(cwd);
    spec.size = size;
    spec.umask = m.umask;
    spec.env.push_back("ZERO_WINDOW=" + w.name);
    // Bytes reach the user's real terminal untouched, so programs must target
    // THAT terminal: its TERM, not an emulator's lowest common denominator.
    spec.env.push_back("TERM=" + (who.term.empty() ? std::string("xterm-256color") : who.term));
    spec.env.push_back("COLORTERM=" + std::string(kColorterm));
    dress(m, spec, who.env ? who.env : m.env);
    // bash and zsh say how each command went (OSC 133), as fish does itself:
    // the bar's ✓ ✗ ◌ need nothing set up (your dotfiles untouched)
    sys::add_shell_hooks(spec);
    if (live) {  // handed over: its shell is running already, on this terminal
        t.pid = live->pid;
        fx.cmds.emplace_back(Adopt{id, live->fd, live->pid, live->pending});
    } else if (m.defer_spawns) {  // (restoring: started with its window, or a moment later)
        m.spawn_later.emplace_back(id, std::move(spec));
    } else {
        fx.cmds.emplace_back(Spawn{id, std::move(spec)});
    }
    // a new tab opens right after the one you're on (as browsers do)
    if (listed) {
        auto where_ = std::ranges::find(w.tabs, w.active);
        w.tabs.insert(where_ == w.tabs.end() ? w.tabs.end() : where_ + 1, id);
        if (!w.active) w.active = id;
    }
    m.dirty = m.layout_dirty = true;
    Tab& made = m.tabs.emplace(id, std::move(t)).first->second;
    made.history_cap = m.history_cap;
    mark_stale(m, made);  // (never saved yet)
    retarget_history(m);
    return made;
}

Window& create_window(Model& m, std::string name, std::string_view cwd, std::int64_t now) {
    const WindowId id{m.next_window++};
    Window w;
    w.id = id;
    w.name = unique_window_name(m, text::plain(name), cwd);
    w.created_ms = now;
    w.used = ++m.clock;
    m.dirty = m.layout_dirty = true;
    return m.windows.emplace(id, std::move(w)).first->second;
}

/// Tabs named after their folder can collide (two shells in .../a/zero and
/// .../b/zero both say "zero"): give each such clash the parent folders it
/// needs to tell them apart, "a/zero" and "b/zero". Tabs in the very same
/// folder stay alike (their numbers tell them apart); named tabs and tabs
/// running a program are left as they are.
void disambiguate(std::vector<proto::TabInfo>& tabs, const std::vector<bool>& from_folder) {
    const auto parts = [](const std::string& cwd) {
        std::vector<std::string> out;  // innermost first
        std::string_view s = cwd;
        while (!s.empty() && paths::is_sep(s.back())) s.remove_suffix(1);
        while (!s.empty()) {
            const auto cut = paths::last_sep(s);
            out.emplace_back(cut == s.npos ? s : s.substr(cut + 1));
            if (cut == s.npos) break;
            s = s.substr(0, cut);
            while (!s.empty() && paths::is_sep(s.back())) s.remove_suffix(1);
        }
        return out;
    };
    const std::size_t n = std::min(tabs.size(), from_folder.size());
    for (std::size_t i = 0; i < n; ++i) {
        if (!from_folder[i]) continue;
        std::vector<std::size_t> group;
        for (std::size_t j = 0; j < n; ++j)
            if (from_folder[j] && tabs[j].label == tabs[i].label) group.push_back(j);
        if (group.size() < 2 || group[0] != i) continue;  // (each clash once, from its first member)
        std::vector<std::vector<std::string>> p;
        for (const auto j : group) p.push_back(parts(tabs[j].cwd));
        // the fewest folders that make every distinct cwd's label distinct
        for (std::size_t depth = 2; depth <= 4; ++depth) {
            std::vector<std::string> cand;
            for (const auto& pp : p) {
                std::string l;
                for (std::size_t k = std::min(depth, pp.size()); k-- > 0;) l += (l.empty() ? "" : "/") + pp[k];
                cand.push_back(l);
            }
            bool clash = false;
            for (std::size_t a = 0; a < group.size() && !clash; ++a)
                for (std::size_t b = a + 1; b < group.size(); ++b)
                    if (cand[a] == cand[b] && tabs[group[a]].cwd != tabs[group[b]].cwd) { clash = true; break; }
            if (!clash || depth == 4) {
                bool distinct_cwds = false;
                for (const auto j : group) distinct_cwds = distinct_cwds || tabs[j].cwd != tabs[group[0]].cwd;
                if (distinct_cwds)
                    for (std::size_t a = 0; a < group.size(); ++a) tabs[group[a]].label = cand[a];
                break;
            }
        }
    }
}

/// A tab's live preview for the menu: painted again only when it printed
/// (or was resized) since the last one -- an idle tab costs a copy.
const proto::ScreenShot& preview_of(const Model& m, const Tab& t, const Tab& lead) {
    std::uint64_t gen = t.out_gen;
    if (is_split(t)) {
        for (const TabId p : frames_of(t))
            if (const auto it = m.tabs.find(p); it != m.tabs.end()) gen += it->second.out_gen << 1;
        gen += static_cast<std::uint64_t>(t.area.cols) << 40 | static_cast<std::uint64_t>(t.area.rows) << 52;
    } else {
        gen = lead.out_gen + (static_cast<std::uint64_t>(lead.id.v) << 44);  // (another buffer shown: another preview)
    }
    if (t.shot_gen != gen || gen == 0) {
        t.shot = is_split(t) ? split_shot(m, t) : term::screen_shot(*lead.term(), 200, 400);
        t.shot_gen = gen;
    }
    return t.shot;
}

/// What the bar and the menu show of one tab: the buffer it shows speaks
/// for it (several frames: the focused one's). `preview`: with its live screen.
/// Busy, as the bar's close question means it: a command running (OSC 133),
/// a full-screen program, or a foreground program that isn't a shell.
bool busy(const Tab& b) {
    static constexpr std::string_view shells[] = {"bash", "zsh", "fish", "sh", "dash", "nu", "elvish", "xonsh", "ksh", "tcsh"};
    const bool shell = b.program.empty() || std::ranges::find(shells, b.program) != std::end(shells);
    return b.peek().commands.in_progress() != nullptr || b.peek().screen.on_alt_screen() || !shell;
}

proto::TabInfo tab_info(const Model& m, const Tab& t, bool preview) {
    const Tab* lead = shown_of(m, t);
    if (is_split(t))
        if (const int li = leaf_index(t.layout, t.focus_frame); li >= 0)
            if (const auto f = m.tabs.find(t.layout[static_cast<std::size_t>(li)].buffer); f != m.tabs.end()) lead = &f->second;
    proto::TabInfo i;
    i.id = t.id.v;
    i.name = t.name;
    i.label = t.name.empty() ? label_of(*lead) : t.name;
    i.title = lead->peek().title;
    i.cwd = tab_cwd(*lead);
    i.size = tab_size(m, t);
    i.panes = static_cast<std::uint8_t>(std::min<std::size_t>(frames_of(t).size(), 255));
    i.zoomed = t.zoom;
    i.created_ms = t.created_ms;
    i.active_ms = t.active_ms;
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    if (t.unseen_ms > 0) i.quiet_ms = std::max<std::int64_t>(0, now - t.unseen_ms);
    i.bell = t.bell;
    i.done = t.done;
    i.nested = t.nested;
    i.alt_screen = lead->peek().screen.on_alt_screen();
    i.running = lead->peek().commands.in_progress() != nullptr;
    {
        const auto& log = lead->peek().commands;
        const auto* b = log.in_progress() ? log.in_progress() : log.last_completed();
        const auto& scr = lead->peek().screen;
        if (b && (!b->line.empty() || (b->input_row >= 0 && b->output_row > b->input_row))) {
            i.command = typed_line(*b, scr, 160);
            if (b->finished()) {
                i.exit = static_cast<std::int16_t>(std::clamp(*b->exit_code, 0, 255));
                i.took_ms = b->duration_ms();
            } else if (b->start_ms > 0) {
                i.took_ms = std::max<std::int64_t>(0, now - b->start_ms);
            }
        }
    }
    i.program = lead->program;
    if (preview) i.screen = preview_of(m, t, *lead);
    // closing it ends all its shells: it asks when one is busy
    for (const TabId s : t.layout.empty() ? std::vector<TabId>{t.id} : frames_of(t))
        if (const auto bit = m.tabs.find(s); bit != m.tabs.end() && busy(bit->second)) i.any_busy = true;
    if (is_split(t)) {  // its frames, for the menu: the shell each shows, and which has the keys
        std::vector<std::uint32_t> ids;
        leaf_ids(t.layout, 0, ids);
        for (std::size_t k = 0; k < ids.size(); ++k) {
            if (const int li = leaf_index(t.layout, ids[k]); li >= 0) {
                const TabId b = t.layout[static_cast<std::size_t>(li)].buffer;
                i.frames.push_back(b.v);
                const auto bit = m.tabs.find(b);
                i.frame_labels.push_back(bit == m.tabs.end() ? std::string("shell") : label_of(bit->second));
                // 2: something runs (its title's dot); 1: a program sits open (an
                // editor: closing it still asks); 0: a shell at its prompt
                const Tab* s = bit == m.tabs.end() ? nullptr : &bit->second;
                const bool dot = s && (s->peek().commands.in_progress() != nullptr || (busy(*s) && !s->peek().screen.on_alt_screen()));
                i.frame_running.push_back(dot ? 2 : s && busy(*s) ? 1 : 0);
            }
            if (ids[k] == t.focus_frame) i.focus_frame = static_cast<std::uint8_t>(std::min<std::size_t>(k, 255));
        }
    }
    return i;
}

/// The window/tab list; live previews only for `watch`'s tabs (the window
/// the menu is looking at: the rest aren't on screen, so aren't sent).
proto::Windows listing(const Model& m, bool previews, WindowId watch = {}) {
    proto::Windows out;
    std::vector<bool> from_folder;  // per tab of the window being listed: named after its folder
    for (const auto& [wid, w] : m.windows) {
        proto::WindowInfo wi;
        wi.id = wid.v;
        wi.name = w.name;
        wi.clients = clients_of(m, wid);
        wi.created_ms = w.created_ms;
        wi.active = w.active.v;
        for (const TabId tid : w.tabs) {
            const auto it = m.tabs.find(tid);
            if (it == m.tabs.end()) continue;
            const Tab& t = it->second;
            proto::TabInfo i = tab_info(m, t, previews && (wid == watch || watch.v == proto::kWatchAll));
            wi.active_ms = std::max(wi.active_ms, t.active_ms);
            from_folder.push_back(t.name.empty() && is_shell(i.program));
            wi.tabs.push_back(std::move(i));
        }
        disambiguate(wi.tabs, from_folder);
        from_folder.clear();
        out.list.push_back(std::move(wi));
    }
    return out;
}

/// The window whose previews terminal `c` wants (its menu's).
WindowId watched_window(const Client& c) { return c.watch_window ? WindowId{c.watch_window} : c.window; }

/// Only some tabs' activity changed: just those, as their bar entries.
proto::TabsChanged changed_tabs(const Model& m, const Client& c) {
    proto::TabsChanged out;
    const WindowId watch = watched_window(c);
    for (const TabId id : m.changed) {
        const auto it = m.tabs.find(id);
        if (it == m.tabs.end() || it->second.split_of) continue;
        const bool preview = c.watching && (it->second.window == watch || watch.v == proto::kWatchAll);
        out.tabs.push_back(tab_info(m, it->second, preview));
    }
    return out;
}

/// Tab `t`'s activity changed (output out of sight, its title, a bell, a
/// command done): it goes out with the next Push -- just it.
void touched(Model& m, Tab& t) {
    Tab& root = t.split_of ? (find_tab(m, t.split_of) ? *find_tab(m, t.split_of) : t) : t;
    if (root.queued) return;
    root.queued = true;
    m.changed.push_back(root.id);
}

/// A tab is gone (its shell exited, or it was closed). Its window shows a
/// neighbour; a window with no tabs left closes, and its terminals are told.
void repaint(Model& m, Tab& root, Fx& fx) {
    each_viewer(m, root.id, [&](Client& o) {
        o.drag_node = -1;  // the layout changed under any border being dragged
        // Split or joined: the terminal switches mode first (panes take the
        // whole window, one pane is inline again: shows_fullscreen), then the
        // tab comes, painted for that mode -- on the same socket, in order.
        // Told too when its one frame shows another buffer: keys that went
        // straight to the old buffer's terminal (DirectInput) must stop.
        const TabId buf = is_split(root) ? TabId{} : shown_of(m, root)->id;
        if (o.told_split != is_split(root) || o.told_buffer != buf) {
            o.told_split = is_split(root);
            o.told_buffer = buf;
            fx.send(o, proto::TabShape{root.id.v, o.told_split});
        }
        if (o.synced) return resync(m, o, root, true, fx);
        o.mirror = {};
        o.dirty = true;
    });
}

/// A tab of frames has one left: it's inline again, and the buffer that
/// frame shows takes the whole space.
void unsplit(Model& m, Tab& root, Fx& fx) {
    if (root.layout.size() != 1) root.layout.clear();
    if (root.layout.size() == 1 && root.layout.front().buffer == root.id) root.layout.clear();
    root.focus_frame = 0;
    root.zoom = false;
    Tab& b = *shown_of(m, root);
    if (root.area.cols >= 2 && root.area.rows >= 2 && b.size != root.area) buffer_resized(m, b, root.area, fx);
}

/// Tab `t`'s frame `frame` goes: its neighbours take the space;
/// a tab left with one frame of its own buffer is a plain tab again (inline).
/// The buffer isn't touched -- it runs on wherever it lives.
void drop_frame(Model& m, Tab& t, std::uint32_t frame, Fx& fx) {
    if (leaf_index(t.layout, frame) < 0) return;
    for (auto& [_, c] : m.clients)
        if (c.tab == t.id) c.frame_rows.erase(frame);
    if (t.layout.size() == 1) {
        t.area = tab_size(m, t);  // (the size it had: its own shell takes it)
        t.layout.clear();  // its one frame showed another buffer: back to its own
    } else {
        remove_leaf(t.layout, frame);
        if (t.focus_frame == frame) {
            std::vector<std::uint32_t> ids;
            leaf_ids(t.layout, 0, ids);
            t.focus_frame = ids.empty() ? 0 : ids.front();
        }
    }
    const bool one = t.layout.size() <= 1;
    if (t.layout.size() == 1 && t.layout.front().buffer == t.id) t.layout.clear();
    if (one) unsplit(m, t, fx);
    else apply_layout(m, t, fx);
    normalize(m, t);
    repaint(m, t, fx);
    m.dirty = m.layout_dirty = true;
}

/// The frame of tab `t` showing shell `b` goes.
void drop_frames_of(Model& m, Tab& t, TabId b, Fx& fx) {
    for (;;) {
        std::uint32_t f = 0;
        for (const auto& n : t.layout)
            if (n.buffer && n.buffer == b) f = n.frame;
        if (!f) return;
        drop_frame(m, t, f, fx);
    }
}

void end_tab(Model& m, TabId tid, std::string_view why, Fx& fx);
void left_window(Model& m, WindowId wid, TabId tid, const std::string& ref, std::string_view why, Fx& fx);

FrameTitle frame_title(const Model& m, const Tab& root, const FrameRect& r) {
    FrameTitle t;
    const auto it = m.tabs.find(r.buffer);
    if (it == m.tabs.end()) return t;
    const Tab& s = it->second;
    t.name = label_of(s);
    // the dot: something is running -- a command (OSC 133) or a program that
    // isn't a shell, unless it's a full-screen one that just sits open (an
    // editor isn't "running" the way a build is)
    t.busy = s.peek().commands.in_progress() != nullptr || (busy(s) && !s.peek().screen.on_alt_screen());
    // the command running, when the name doesn't already say it
    if (std::string line = text::plain(running_in(s)); !line.empty() && line != t.name) {
        t.note = cut_to(line, 40);
    }
    const auto add = [&](std::string words, std::string sym) {
        t.note += (t.note.empty() ? "" : " · ") + words;
        t.note_short += (t.note_short.empty() ? "" : " · ") + sym;
    };
    std::vector<std::uint32_t> order;
    leaf_ids(root.layout, 0, order);
    const auto number_of = [&](std::uint32_t frame) {
        for (std::size_t k = 0; k < order.size(); ++k)
            if (order[k] == frame) return static_cast<int>(k) + 1;
        return 0;
    };
    // zoomed: the others are still there
    if (root.zoom && order.size() > 1)
        add("zoomed, " + std::to_string(number_of(r.frame)) + " of " + std::to_string(order.size()) + " · ⌃A z: all",
            std::to_string(number_of(r.frame)) + " of " + std::to_string(order.size()));
    return t;
}

/// Close tab `r`: its frames go, and every shell in them ends.
void close_tab(Model& m, Tab& r, std::string_view why, Fx& fx) {
    const TabId rid = r.id;
    for (const TabId p : std::vector<TabId>(r.owned)) {
        fx.cmds.emplace_back(Hangup{p});
        m.tabs.erase(p);
        for (auto& [_, c] : m.clients) {
            c.shown.erase(p.v);
            c.readings.erase(p.v);
            if (c.pics.kitty) fx.output(c, term::drop_pictures(c.pics, p.v));
        }
    }
    r.owned.clear();
    r.layout.clear();
    r.focus_frame = 0;
    r.zoom = false;
    fx.cmds.emplace_back(Hangup{rid});
    end_tab(m, rid, why, fx);
}

void end_tab(Model& m, TabId tid, std::string_view why, Fx& fx) {
    auto it = m.tabs.find(tid);
    if (it == m.tabs.end()) return;
    if (it->second.split_of) {  // a frame's shell ended: its frame goes, out of its home
        Tab* root = find_tab(m, it->second.split_of);
        if (root) std::erase(root->owned, tid);
        if (root && !root->layout.empty()) {
            drop_frames_of(m, *root, tid, fx);
            it = m.tabs.find(tid);
        }
        if (it != m.tabs.end()) m.tabs.erase(it);
        m.dirty = m.layout_dirty = true;
        for (auto& [_, c] : m.clients) {
            c.shown.erase(tid.v);
            c.readings.erase(tid.v);
            if (c.pics.kitty) fx.output(c, term::drop_pictures(c.pics, tid.v));
        }
        return;
    }
    if (!it->second.owned.empty()) {
        // the tab's own shell ended, but it has other frames: the tab lives
        // on, the first of them its own now
        Tab& t = it->second;
        TabId heir{};
        for (const TabId p : frames_of(t))
            if (p != tid && std::ranges::find(t.owned, p) != t.owned.end()) heir = heir ? heir : p;
        if (!heir) heir = t.owned.front();
        if (Tab* h = heir ? find_tab(m, heir) : nullptr) {
            h->layout = t.layout;
            h->next_frame = t.next_frame;
            std::uint32_t focus = t.focus_frame;
            for (;;) {
                std::uint32_t f = 0;
                for (const auto& n : h->layout)
                    if (n.buffer == tid) f = n.frame;
                if (!f) break;
                remove_leaf(h->layout, f);
            }
            ensure_frame_ids(*h);
            if (leaf_index(h->layout, focus) < 0) {
                focus = 0;
                for (const auto& n : h->layout)
                    if (n.buffer == heir && !focus) focus = n.frame;
            }
            h->focus_frame = focus;
            h->area = t.area;
            h->zoom = t.zoom;
            h->split_of = {};
            h->name = t.name;
            h->owned = t.owned;
            std::erase(h->owned, heir);
            for (const TabId p : h->owned)
                if (Tab* o = find_tab(m, p)) o->split_of = heir;
            if (Window* w = find_window(m, t.window)) {
                std::ranges::replace(w->tabs, tid, heir);
                if (w->active == tid) w->active = heir;
                if (w->previous == tid) w->previous = heir;
            }
            const std::string wname = find_window(m, t.window) ? find_window(m, t.window)->name : std::string{};
            for (auto& [_, c] : m.clients)
                if (c.attach_mode && c.tab == tid) c.tab = heir;
            m.tabs.erase(it);
            if (h->layout.size() <= 1) unsplit(m, *h, fx);
            else apply_layout(m, *h, fx);
            normalize(m, *h);
            for (auto& [_, c] : m.clients)
                if (c.attach_mode && c.tab == heir) attached(c, *h, wname, fx);
            repaint(m, *h, fx);
            m.dirty = m.layout_dirty = true;
            return;
        }
    }
    const WindowId wid = it->second.window;
    const std::string ref = tab_ref(m, it->second);  // (before it's gone: its number)
    m.tabs.erase(it);
    left_window(m, wid, tid, ref, why, fx);
}

/// Tab `tid` is no longer one of window `wid`'s tabs (it ended, or it closed
/// and its shell lives on elsewhere): the window shows a neighbour; a window
/// with no tabs left closes, and its terminals are told.
void left_window(Model& m, WindowId wid, TabId tid, const std::string& ref, std::string_view why, Fx& fx) {
    for (auto& [_, c] : m.clients) {
            c.shown.erase(tid.v);
            c.readings.erase(tid.v);
            if (c.pics.kitty) fx.output(c, term::drop_pictures(c.pics, tid.v));
        }  // (what each terminal remembered of it: gone with it)
    m.dirty = m.layout_dirty = true;
    if (Window* w = find_window(m, wid)) {
        auto pos = std::ranges::find(w->tabs, tid);
        const std::size_t idx = static_cast<std::size_t>(pos - w->tabs.begin());
        if (pos != w->tabs.end()) w->tabs.erase(pos);
        if (w->previous == tid) w->previous = {};
        if (w->tabs.empty()) {
            const std::string name = w->name;
            each_client_of(m, wid, [&](Client& c) {
                fx.send(c, proto::Bye{"window " + name + " closed", true});
                fx.cmds.emplace_back(DropClient{c.id});
                c.attach_mode = false;  // gone from the server's point of view
                c.window = {};
                c.tab = {};
            });
            m.windows.erase(wid);
        } else if (w->active == tid) {
            // the last-used tab if there is one, else the one that slid into place
            TabId next = w->previous && find_tab(m, w->previous) ? w->previous : w->tabs[std::min(idx, w->tabs.size() - 1)];
            w->active = {};
            if (Tab* t = find_tab(m, next)) select_tab(m, *w, *t, fx, nullptr, ref + " " + std::string(why));
        } else if (Tab* t = find_tab(m, w->active)) {  // (a terminal was on it by itself: back with the window)
            each_client_of(m, wid, [&](Client& c) {
                if (c.tab != tid) return;
                c.follow = {};
                c.follow_n = 0;
                c.why = ref + " " + std::string(why);
                show(m, c, *t, true, fx);
            });
        }
    }
    if (m.tabs.empty() && !m.shutting_down) {
        std::fprintf(stderr, "zero: no tabs left; the server exits\n");
        if (m.saving) {
            // a write is under way: answer nobody now, write "nothing left"
            // after it (never before: it would bring the tabs back), then end
            fx.cmds.emplace_back(Persist{{}, true, false});
            m.save_again = true;
            m.quit_after = true;
        } else {
            fx.cmds.emplace_back(Persist{Server::save(m, 0), true});  // nothing left: nothing to bring back (and nobody answered after)
            fx.cmds.push_back(Cmd::quit(0));                      // and nothing to keep alive
        }
    } else if (!m.shutting_down) {
        // a tab (or window) you closed is gone for good -- saved now, not in a
        // second (a crash in between mustn't bring it back), in the background
        request_save(m, fx);
        m.layout_dirty = false;
    }
}

/// A tab's colours are the terminal's it is used in: what a program in it is
/// told when it asks (OSC 10/11/4) -- its background to fade into, its palette
/// to tint with. toe would answer with a scheme of its own; the server draws
/// nothing in RGB from these, so only the answers change. A program told
/// about scheme changes (mode 2031) hears of a new one. Unchanged: nothing.
void tell_colors(Tab& t, const proto::Colors& c, Fx& fx) {
    if (c.fg == proto::kNoRgb || c.bg == proto::kNoRgb) return;  // (the terminal didn't say: keep toe's, as before)
    const auto rgb_of = [](std::uint32_t v) {
        return toe::rgb(static_cast<std::uint8_t>(v >> 16), static_cast<std::uint8_t>(v >> 8), static_cast<std::uint8_t>(v));
    };
    auto& s = t.term_->screen;  // (term_, not term(): a tab whose past is still coming needn't be fed for this)
    const auto& p = s.palette();
    std::array<toe::Rgb, 16> ansi{};
    for (std::uint8_t i = 0; i < 16; ++i)
        ansi[i] = i < c.palette.size() && c.palette[i] != proto::kNoRgb ? rgb_of(c.palette[i]) : p.base_index(i);
    const toe::Rgb fg = rgb_of(c.fg), bg = rgb_of(c.bg);
    bool same = p.base_fg() == fg && p.base_bg() == bg;
    for (std::uint8_t i = 0; same && i < 16; ++i) same = p.base_index(i) == ansi[i];
    if (same) return;  // (set again, it would drop the program's own OSC 4/10/11 edits)
    s.set_base_palette(ansi, fg, bg);
    if (std::string r = s.take_color_scheme_report(); !r.empty()) fx.cmds.emplace_back(ToPty{t.id, std::move(r)});
}

/// Every shell in window `wid` (its tabs and their frames' buffers) takes `c`'s colours.
void tell_colors(Model& m, WindowId wid, const Client& c, Fx& fx) {
    for (auto& [_, t] : m.tabs)
        if (t.window == wid) tell_colors(t, c.colors, fx);
}

/// Two terminals of two sizes typed in at once -- a key in one within kAtOnceMs
/// of the other's: the tab changes size this often in a row, no more -- then it
/// keeps the size it has until the terminal that has it pauses for kPauseMs. (One
/// typed straight into says so every half second.) Going from one to the other
/// isn't that: it takes the size with the first key, every time.
constexpr int kTurns = 3;
constexpr std::int64_t kAtOnceMs = 250, kPauseMs = 750;

/// Tab `t` has the size of another terminal than `c`, used in the last `ms`.
bool taken(const Model& m, const Client& c, const Tab& t, std::int64_t now, std::int64_t ms) {
    const proto::Size size = tab_size(m, t);
    return c.size != size && std::ranges::any_of(m.clients, [&](const auto& kv) {
        const Client& o = kv.second;
        return o.id != c.id && o.attach_mode && o.tab == t.id && o.size == size && now - o.input_ms < ms;
    });
}

/// The terminal used last (a key, focus, click or scroll), or attached with a size, is now in charge.
void make_active(Model& m, Client& c, Tab& t, Fx& fx) {
    if (c.input_ms - t.turn_ms > 2 * kPauseMs) t.turns = 0;
    c.wants_size = t.turns >= kTurns && taken(m, c, t, c.input_ms, kPauseMs);
    const bool at_once = taken(m, c, t, c.input_ms, kAtOnceMs);
    if (c.wants_size || at_once) t.turn_ms = c.input_ms;
    if (c.wants_size) return;  // (its keys go in; it mirrors until then: Tick)
    t.turns += at_once;
    tell_colors(t, c.colors, fx);  // (its colours too: two terminals with two schemes on one window)
    if (c.synced && c.size == tab_size(m, t)) return;
    std::vector<std::pair<Tab*, proto::Size>> had;
    if (!is_split(t)) had.emplace_back(shown_of(m, t), shown_of(m, t)->size);
    else
        for (const TabId id : frames_of(t))
            if (Tab* b = find_tab(m, id)) had.emplace_back(b, b->size);
    resize_tab(m, t, c.size, fx);
    for (const auto& [b, size] : had)
        if (b->size != size) b->resized_ms = c.input_ms;
    resync(m, c, t, true, fx);
}

std::string first_line(std::string s, std::size_t max) {
    if (auto nl = s.find('\n'); nl != s.npos) s.resize(nl);
    while (!s.empty() && s.back() == ' ') s.pop_back();
    if (s.size() > max) {
        std::size_t cut = max - 1;
        while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;  // (a whole character: never half of one)
        s = s.substr(0, cut) + "…";
    }
    return s;
}

std::string human_ms(std::int64_t ms) {
    if (ms < 60'000) return std::to_string(ms / 1000) + "s";
    if (ms < 3'600'000) return std::to_string(ms / 60'000) + "m" + std::to_string(ms / 1000 % 60) + "s";
    return std::to_string(ms / 3'600'000) + "h" + std::to_string(ms / 60'000 % 60) + "m";
}

/// Coming back to window `w`: what happened while nobody looked, in a line.
///   resumed work · away 2h 5m · 2 build ✓ · 3 tests ✗ · 4 logs !
/// (Before it's shown: showing a tab clears its marks.)
std::string welcome_back(const Model& m, const Window& w) {
    std::string s = "resumed " + w.name;
    if (w.left_ms > 0)
        if (const auto away = wall_ms() - w.left_ms; away >= 60'000) {
            const auto mins = away / 60'000, days = mins / 1440, hours = mins / 60 % 24;
            s += " · away ";
            if (days) s += std::to_string(days) + "d" + (hours ? " " + std::to_string(hours) + "h" : "");
            else if (hours) s += std::to_string(hours) + "h" + (mins % 60 ? " " + std::to_string(mins % 60) + "m" : "");
            else s += std::to_string(mins) + "m";
        }
    int quiet_output = 0;
    for (const TabId id : w.tabs) {
        const auto it = m.tabs.find(id);
        if (it == m.tabs.end()) continue;
        const Tab* t = &it->second;
        // (a bell first, as on the bar: the command that rang it has usually
        // finished too, and its ✓ would hide that it asked for you)
        if (t->bell) s += " · " + tab_ref(m, *t) + " !";
        else if (t->done == 1) s += " · " + tab_ref(m, *t) + " ✓";
        else if (t->done == 2) s += " · " + tab_ref(m, *t) + " ✗";
        else if (t->unseen_ms > 0) ++quiet_output;
    }
    if (quiet_output == 1) s += " · 1 tab has new output";
    else if (quiet_output > 1) s += " · " + std::to_string(quiet_output) + " tabs have new output";
    return s;
}

/// The tab itself is about to go: the shells of its other frames go with it.
void drop_frames(Model& m, Tab& root, Fx& fx) {
    root.layout.clear();
    const std::vector<TabId> owned = root.owned;
    root.owned.clear();
    for (const TabId p : owned)
        if (find_tab(m, p)) {
            fx.cmds.emplace_back(Hangup{p});
            m.tabs.erase(p);
            for (auto& [_, c] : m.clients) {
            c.shown.erase(p.v);
            c.readings.erase(p.v);
            if (c.pics.kitty) fx.output(c, term::drop_pictures(c.pics, p.v));
        }
        }
    for (auto& [_, c] : m.clients)
        if (c.tab == root.id) c.drag_node = -1;
}

// ── client messages ───────────────────────────────────────────────────────

/// Restarting: everyone's ready (or it's time): the hand-off, queued. The
/// terminals are told nothing more -- their connections close with the
/// exec, and each comes back by itself (Restarting told it how).
void queue_handoff(Model& m, Fx& fx) {
    m.handed = true;
    const auto t0 = std::chrono::steady_clock::now();
    handoff::State h = Server::handoff(m);
    if (std::getenv("ZERO_TRACE_START"))
        std::fprintf(stderr, "zero: hand-off of %zu window(s) built in %.1f ms\n", m.windows.size(),
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    for (const auto& [_, c] : m.clients) h.resuming += c.attach_mode && c.hello && c.restart_ready;
    fx.cmds.emplace_back(Handoff{m.restarting, std::move(h)});
}

struct OnClient {
    Model& m;
    Client& c;
    Fx& fx;
    std::int64_t now;

    Tab* current() { return c.tab ? find_tab(m, c.tab) : nullptr; }
    Window* window() { return c.window ? find_window(m, c.window) : nullptr; }

    void open_window(Window& w) {
        Tab* t = find_tab(m, w.active);
        if (!t && !w.tabs.empty()) t = find_tab(m, w.tabs.front());
        if (!t) return;
        w.active = t->id;
        w.used = ++m.clock;
        show(m, c, *t, true, fx);
    }

    void operator()(const proto::Hello& h) {
        c.hello = true;
        c.size = sane(h.size);
        c.term = h.term;
        if (!h.env.empty()) c.env = std::make_shared<const std::vector<std::string>>(h.env);
        c.history = h.history;
        c.mode_fullscreen = h.fullscreen;
        c.live_view = h.live_view;
        c.place = h.place;
        if (h.umask <= 0777) m.umask = h.umask;
        if (h.mode != proto::HelloMode::attach) return;
        c.attach_mode = true;
        if (c.env) m.env = c.env;
        c.input_ms = now;  // (just opened: the terminal in use)
        if (h.resume && !h.window.empty()) {
            // Back after an upgrade, in the same terminal: no welcome, no menu,
            // no divider -- it carries on as if nothing happened. The terminal
            // that wasn't in use stays a mirror.
            if (Window* w = find_window(m, h.window)) {
                c.resume_exact = true;
                c.keep_rows = std::max(0, h.keep_rows);
                if (!h.in_use) {  // (a mirror before: it doesn't take the size by coming back first)
                    c.input_ms = 0;
                    w->input_ms = std::max<std::int64_t>(w->input_ms, 1);
                    for (const TabId id : w->tabs)
                        if (Tab* t = find_tab(m, id)) t->input_ms = std::max<std::int64_t>(t->input_ms, 1);
                }
                // (on the tab it was on: the window's may be another terminal's)
                Tab* own = h.tab_at > 0 && h.tab_at <= w->tabs.size() ? find_tab(m, w->tabs[h.tab_at - 1u]) : nullptr;
                if (own && own->id != w->active) show(m, c, *own, true, fx);
                else open_window(*w);
                // its terminal's back: this window's shells go on (another's
                // still wait for theirs); everyone back, nothing's held
                if (w->awaited > 0 && --w->awaited == 0) fx.cmds.emplace_back(HoldPtys{false, tabs_of(m, w->id)});
                if (m.resuming > 0 && --m.resuming == 0) fx.cmds.emplace_back(HoldPtys{false});
                return;
            }
        }
        Window* w = h.window.empty() ? most_recent(m) : find_window(m, h.window);
        const bool resumed = w && h.window.empty();
        // Selection is global, but a terminal returning to a window it has
        // shown before gets a quiet return; a new terminal can be offered other windows.
        c.own = resumed && !h.place.empty() && !h.place.starts_with("tty:") && std::ranges::find(w->places, h.place) != w->places.end();
        std::string welcome = resumed ? welcome_back(m, *w) : std::string{};
        if (c.own) {
            int others = 0;
            for (const auto& [id, o] : m.windows) others += id != w->id && clients_of(m, id) == 0;
            if (others) welcome += " · " + std::to_string(others) + (others == 1 ? " more window" : " more windows");
        }
        if (!w) {
            if (!h.window.empty() && !h.create) {
                fx.send(c, proto::Bye{"no window named '" + h.window + "'", false});
                fx.cmds.emplace_back(DropClient{c.id});
                return;
            }
            w = &create_window(m, h.window, h.cwd, now);
            Tab& t = create_tab(m, *w, h.size, h.cwd, h.command, c, now, fx);
            // Inline, the new window starts where you ran zero: right under your
            // prompt, like any program. Its screen begins on the terminal's
            // cursor row; the rows above are yours and stay (zero never paints
            // them), going up into your scrollback as output comes.
            if (!c.mode_fullscreen && h.cursor_row > 0 && h.cursor_row < h.size.rows) {
                (void)toe::term::feed_output(*t.term(), "\x1b[" + std::to_string(h.cursor_row + 1) + ";1H");
                c.fresh_tab = t.id;
            }
        }
        open_window(*w);
        if (resumed) fx.notice(c, proto::Level::info, w->name, welcome);
    }

    void operator()(const proto::WantDirect& w) {
        // Always answered (the client holds its keys until it is): with the
        // shell's terminal when granted, without it when not. One pane only --
        // a split tab's keys go to the focused pane, which is the server's call.
        std::string f;
        wire::append_frame(f, proto::ServerMsg{proto::DirectInput{w.tab}});
        Tab* t = current();
        if (!t || t->id.v != w.tab || is_split(*t)) {
            fx.cmds.emplace_back(ToClient{c.id, c.tab, std::move(f), {}});  // refused
            return;
        }
        if (in_use(m, *t) == &c) make_active(m, c, *t, fx);  // (asking isn't using: a mirror stays a mirror until typed in)
        fx.cmds.emplace_back(GiveInput{c.id, focused(m, *t)->id, std::move(f)});  // (the buffer its one frame shows)
    }

    void operator()(const proto::Look& l) { c.look = l; }

    /// Its terminal's own colours: the tabs it's in charge of answer with them.
    void operator()(const proto::Colors& col) {
        c.colors = col;
        if (!c.attach_mode || !c.window) return;
        if (Client* u = in_use(m, c.window); u && u != &c) return;  // (another terminal is in charge there: its colours stand)
        tell_colors(m, c.window, c, fx);
    }

    /// Its cell in px, and whether it draws kitty graphics: pictures in a
    /// split tab's frames show (term/pictures.hpp). Pictures a program
    /// placed are laid out in cells, from the cell size told last.
    void operator()(const proto::Pixels& px) {
        const bool known = px.cell_w > 0 && px.cell_h > 0 && px.cell_w < 512 && px.cell_h < 512;
        if (known) {
            const bool changed = !m.cell_known || m.cell_w != px.cell_w || m.cell_h != px.cell_h;
            m.cell_known = true;
            m.cell_w = px.cell_w;
            m.cell_h = px.cell_h;
            // the shells' terminals have a size in pixels now (a program that scales a picture to the window reads it)
            if (changed)
                for (const auto& [_, t] : m.tabs)
                    if (t.size.cols > 0) fx.cmds.emplace_back(SizePty{t.id, t.size, cell_px(m), cell_px(m, true)});
        }
        const bool kitty = known && px.kitty;
        if (kitty == c.pics.kitty && (!kitty || (c.pics.cell_w == px.cell_w && c.pics.cell_h == px.cell_h))) return;
        c.pics.kitty = kitty;
        c.pics.cell_w = kitty ? px.cell_w : 0;
        c.pics.cell_h = kitty ? px.cell_h : 0;
        if (!kitty) c.pics.placed.clear();
        if (Tab* t = current(); t && is_split(*t)) c.dirty = true;  // (its pictures are shown, or not, in the next paint)
    }

    /// The terminal refused a picture sent to it: sent again with the next paint.
    void operator()(const proto::PictureLost& lost) {
        if (term::refuse_picture(c.pics, lost.id)) c.dirty = true;
    }

    // ready: the last one hands over now (not on the next tick)
    void operator()(const proto::RestartReady&) {
        c.restart_ready = true;
        if (m.restarting.empty() || m.handed) return;
        for (const auto& [_, o] : m.clients)
            if (!o.restart_ready) return;
        queue_handoff(m, fx);
    }

    void operator()(const proto::Typed&) {
        if (Tab* t = current()) make_active(m, c, *t, fx);
    }

    void operator()(const proto::ClipReply& r) {
        if (r.id == 0) {  // a paste, for a program that asked to be told of one
            if (Tab* t = current()) {
                make_active(m, c, *t, fx);
                if (const Tab* f = focused(m, *t); f && f->term_->screen.paste_events()) answer(f->id, r.bytes, fx);
            }
            return;
        }
        const auto it = m.clip_asked.find(r.id);
        if (it == m.clip_asked.end() || it->second.client != c.id) return;
        const Model::ClipAsked a = it->second;
        const auto status = r.bytes.find("status=");
        const bool more = a.kitty && status != r.bytes.npos &&
                          (r.bytes.compare(status + 7, 2, "OK") == 0 || r.bytes.compare(status + 7, 4, "DATA") == 0);
        if (!more) m.clip_asked.erase(it);
        if (find_tab(m, a.tab)) answer(a.tab, a.kitty ? with_clip_id(r.bytes, a.id) : toe::term::osc52_reply(a.targets, r.bytes, a.bel), fx);
    }

    void operator()(const proto::Input& in) {
        Tab* t = current();
        if (!t || in.bytes.empty()) return;
        make_active(m, c, *t, fx);
        fx.cmds.emplace_back(ToPty{focused(m, *t)->id, in.bytes});
    }

    void operator()(const proto::Resize& r) {
        c.size = sane(r.size);
        Tab* t = current();
        if (!t) return;
        if (c.synced && in_use(m, *t) == &c) {  // it has the size: the tab follows it
            Tab& b = *shown_of(m, *t);
            const std::int64_t top = term::screen_top(*b.term());
            resize_tab(m, *t, c.size, fx);
            // Inline, the terminal reflowed too, its bar with it (as wide as
            // the window: narrower, it wraps): its screen moved against its
            // scrollback by `r.moved` rows, the tab's copy by `mine`. Where the
            // terminal pushed more, push as many here -- else the repaint draws
            // a line its scrollback has already.
            const int mine = term::rows_moved_by_resize(*b.term(), top);
            if (!is_split(*t) && !fullscreen_now(c, *t) && !b.term()->screen.on_alt_screen() && r.moved > mine) {
                const int k = std::min<int>(r.moved - mine, b.size.rows - 1);
                std::string up = "\x1b" "7" "\x1b[" + std::to_string(b.size.rows) + ";1H" + std::string(static_cast<std::size_t>(k), '\n') + "\x1b" "8";
                if (k > 0) up += "\x1b[" + std::to_string(k) + "A";
                (void)toe::term::feed_output(*b.term(), up);
                mark_stale(m, b);
            }
            // ...and where it pushed fewer (or pulled more down), those rows go
            // up into its scrollback before the repaint (Redraw), not under it
            if (!is_split(*t) && !fullscreen_now(c, *t) && !b.term()->screen.on_alt_screen() && r.moved < mine)
                c.lead_scroll = std::min<int>(mine - r.moved, b.size.rows);
        } else if (c.size == tab_size(m, *t)) {
            resync(m, c, *t, true, fx);
        } else {
            // (another terminal sizes it: this one mirrors -- its own screen
            // rewrapped; its scrollback has the tab up to about here)
            if (Tab& b = *shown_of(m, *t); c.synced && c.primary_valid && !is_split(*t) && !c.mode_fullscreen && c.inline_buffer == b.id) note_shown(c, b);
            c.synced = false;
            c.mirror = {};
            c.dirty = true;
        }
    }

    void operator()(const proto::SelectTab& st) {
        Window* w = window();
        Tab* t = find_tab(m, TabId{st.tab});
        if (!w || !t || t->window != w->id) return;
        select_tab(m, *w, *t, fx, &c);
    }

    void operator()(const proto::NewTab& nt) {
        Window* w = window();
        if (!w) return;
        std::string cwd = nt.cwd;
        if (cwd.empty())
            if (Tab* cur = current()) cwd = tab_cwd(*cur, true);
        Tab& t = create_tab(m, *w, c.size, cwd, nt.command, c, now, fx);
        select_tab(m, *w, t, fx, &c, "new tab");
    }

    void operator()(const proto::NewWindow& nw) {
        const std::string name = text::plain(nw.name);  // (as it will be kept: what a name is compared as)
        if (!name.empty() && find_window(m, name))
            return fx.notice(c, proto::Level::error, name, "a window named '" + name + "' exists");
        std::string cwd = nw.cwd;
        if (cwd.empty())
            if (Tab* cur = current()) cwd = tab_cwd(*cur, true);
        Window& w = create_window(m, name, cwd, now);
        create_tab(m, w, c.attach_mode ? c.size : proto::Size{80, 24}, cwd, nw.command, c, now, fx);
        if (c.attach_mode) open_window(w);
        else fx.notice(c, proto::Level::success, w.name, "opened window " + w.name);
    }

    void operator()(const proto::Open& o) {
        Window* w = find_window(m, o.window);
        if (!w) return fx.notice(c, proto::Level::error, o.window, "no window named '" + o.window + "'");
        if (w->id == c.window) return;
        open_window(*w);
    }

    void operator()(const proto::Rename& rn) {
        if (rn.tab) {
            Tab* t = find_tab(m, TabId{rn.tab});
            if (!t) return fx.notice(c, proto::Level::error, "", "no such tab");
            if (t->name != rn.to) {
                t->name = text::plain(rn.to);  // empty: back to the automatic label
                m.dirty = m.layout_dirty = true;
            }
            return;
        }
        Window* w = rn.window.empty() ? window() : find_window(m, rn.window);
        if (!w) return fx.notice(c, proto::Level::error, rn.window, "no window named '" + rn.window + "'");
        const std::string to = text::plain(rn.to);  // (as it will be kept: two windows never share a name)
        if (to.empty() || (find_window(m, to) && find_window(m, to) != w))
            return fx.notice(c, proto::Level::error, to, "name '" + to + "' is taken or empty");
        w->name = to;
        m.dirty = m.layout_dirty = true;
        each_client_of(m, w->id, [&](Client& o) {
            if (Tab* t = find_tab(m, o.tab)) {
                o.filter->set_title_prefix(title_prefix(m, *t));
                fx.output(o, "\x1b]2;" + title_prefix(m, *t) + text::plain(t->term()->title) + "\x1b\\");
            }
            if (Tab* ot = find_tab(m, o.tab)) attached(o, *ot, w->name, fx);
        });
        if (!c.attach_mode) fx.notice(c, proto::Level::success, w->name, "renamed to " + w->name);
    }

    void operator()(const proto::Close& cl) {
        if (cl.tab) {
            Tab* t = find_tab(m, TabId{cl.tab});
            if (!t) return fx.notice(c, proto::Level::error, "", "no such tab");
            close_tab(m, *t, "was closed", fx);
            return;
        }
        Window* w = cl.window.empty() ? window() : find_window(m, cl.window);
        if (!w) return fx.notice(c, proto::Level::error, cl.window, "no window named '" + cl.window + "'");
        const std::vector<TabId> tabs = w->tabs;
        for (const TabId t : tabs) {
            if (Tab* tp = find_tab(m, t)) drop_frames(m, *tp, fx);
            fx.cmds.emplace_back(Hangup{t});
            end_tab(m, t, "was closed", fx);
        }
    }

    void operator()(const proto::Cycle& cy) {
        Window* w = window();
        if (!w || w->tabs.empty()) return;
        TabId target{};
        // (from the tab this terminal is on: the window's may be another's)
        if (cy.dir == 0) {
            target = c.tab == w->active ? w->previous : w->active;
        } else {
            auto it = std::ranges::find(w->tabs, c.tab);
            std::size_t i = it == w->tabs.end() ? 0 : static_cast<std::size_t>(it - w->tabs.begin());
            const std::size_t n = w->tabs.size();
            i = cy.dir > 0 ? (i + 1) % n : (i + n - 1) % n;
            target = w->tabs[i];
        }
        if (Tab* t = find_tab(m, target); t && t->id != c.tab) select_tab(m, *w, *t, fx, &c);
    }

    void operator()(const proto::Detach&) {
        const Window* w = window();
        const WindowId wid = c.window;
        fx.send(c, proto::Bye{w ? "detached; window " + w->name + " keeps running" : "detached", false});
        fx.cmds.emplace_back(DropClient{c.id});
        // The window is nobody's now (its terminal is leaving): a bare `zero`
        // may bring it back, and the panel stops calling it "open elsewhere".
        c.attach_mode = false;
        c.window = {};
        c.tab = {};
        c.follow = {};
        if (Window* left = find_window(m, wid); left && clients_of(m, wid) == 0) left->left_ms = wall_ms();
        // (its tabs keep the size they had here: a terminal still showing
        // them mirrors until it's used)
    }

    void operator()(const proto::List&) { fx.send(c, listing(m, c.watching, watched_window(c))); }

    void operator()(const proto::Watch& w) {
        const bool news = w.on && (!c.watching || c.watch_window != w.window);
        c.watching = w.on;
        c.watch_window = w.window;
        if (news && c.attach_mode) fx.send(c, listing(m, true, watched_window(c)));  // (that window's previews, at once)
    }

    void operator()(const proto::SetMode& sm) {
        c.live_view = sm.live_view;
        if (c.mode_fullscreen == sm.fullscreen) return;
        Tab* t = current();
        const bool was = t && fullscreen_now(c, *t);
        if (t && sm.fullscreen) leaving_inline(m, c, *t);
        c.mode_fullscreen = sm.fullscreen;
        if (!t || fullscreen_now(c, *t) == was) return;
        // the terminal switched: the tab, in its new mode
        if (c.size == tab_size(m, *t)) return resync(m, c, *t, true, fx);
        c.synced = false;
        c.mirror = {};
        c.dirty = true;
    }

    void operator()(const proto::Use&) {
        if (Tab* t = current()) make_active(m, c, *t, fx);
    }

    void operator()(const proto::Scroll& sc) {
        Tab* t = current();
        if (!t || (sc.tab && sc.tab != t->id.v)) return;  // (another tab by now: Attached is on its way)
        if (!sc.again) make_active(m, c, *t, fx);  // (output came while it reads: that is no use of it)
        show_history(sc);
    }

    /// (`proto::Scroll`, and one that waited.)
    void show_history(const proto::Scroll& sc) {
        c.scroll_waits.erase(sc.of);
        Tab* t = current();
        if (!t || (sc.tab && sc.tab != t->id.v)) return;
        Tab* active = focused(m, *t);
        if (!active) return;
        std::optional<FrameRect> frame;
        int cols = c.size.cols;
        int rows = std::clamp<int>(sc.rows, 1, 500);
        if (is_split(*t)) {
            const Laid l = lay(*t);
            const FrameRect* r = rect_of(l, t->focus_frame);
            if (sc.of)  // (the frame it reads, whichever has the keys)
                for (const auto& fr : l.frames)
                    if (Tab* b = fr.buffer.v == sc.of ? find_tab(m, fr.buffer) : nullptr) r = &fr, active = b;
            if (r) {
                frame = frame_on(m, c, *t, *r);
                if (frame->h <= 0) {
                    proto::HistoryView none;
                    none.of = active->id.v;
                    none.hidden = true;
                    return fx.send(c, std::move(none));
                }
                cols = frame->w;
                rows = frame->h;
            }
        }
        const auto& tm = *active->term();
        proto::HistoryView hv;
        hv.of = sc.of && sc.of != active->id.v ? 0 : active->id.v;
        if (frame) hv.x = frame->x, hv.y = frame->y, hv.w = frame->w, hv.h = frame->h;
        const std::int64_t base = term::history_base(tm, rows);
        if (reprint_due(*active, now) || (sc.pushed > 0 ? !settle_reading(c, *active, base, now) : active->reprint_ms > 0 && reprinting(*active, now))) {
            c.scroll_waits[sc.of] = sc;
            return;
        }
        hv.pushed = sc.pushed ? sc.pushed : 1ull << 40;  // (a count of its own, from anywhere: it goes down as well)
        hv.offset = sc.offset;
        const auto rd = c.readings.find(active->id.v);
        if (sc.pushed > 0 && rd != c.readings.end()) {  // output or another width since: the same text is elsewhere
            hv.pushed = rd->second.told + static_cast<std::uint64_t>(reading_up(c, rd->second, *active, base) - rd->second.up);
            hv.offset = static_cast<std::int32_t>(std::clamp<std::int64_t>(sc.offset + static_cast<std::int64_t>(hv.pushed - sc.pushed), 0, 1 << 30));
        }
        hv.find = sc.find;
        if (!sc.find.empty() && sc.dir != 0) {
            // jump: the next match, put a third of the way down the view
            int col = 0;
            const std::int64_t at = term::find_row(tm, sc.find, sc.from, sc.dir, sc.from < 0, col);
            if (at >= 0) {
                hv.match = at;
                hv.offset = static_cast<std::int32_t>(base - (at - rows / 3));
            } else {
                hv.missed = true;
                hv.match = sc.from;
            }
        }
        hv.shot = term::history_shot(tm, hv.offset, rows, cols, hv.total);
        if (!sc.again || rd == c.readings.end()) note_reading(c, *active, base, hv.offset, hv.pushed, rows);
        if (!sc.again && scrolls_along(c, *t)) {
            active->live_by = c.id;
            each_viewer(m, t->id, [&](Client& o) {
                if (&o != &c && scrolls_along(o, *t)) follow_to(m, o, *t, *active, hv.offset, fx);
            });
        }
        if (!sc.find.empty()) {
            const std::int64_t first = base - hv.offset;
            hv.marks = term::find_marks(tm, sc.find, first, rows);
            const std::int64_t cur = hv.match >= 0 ? hv.match : sc.from;
            for (auto& mk : hv.marks) mk.current = first + mk.row == cur;
        }
        fx.send(c, std::move(hv));
    }

    void operator()(const proto::ScrollEnd& e) {
        Tab* t = find_tab(m, TabId{e.tab});
        if (!t || !c.live_view) return;
        const auto end = [&](Tab* b) {
            if (b && (!e.of || b->id.v == e.of)) b->live_by = {};
        };
        end(shown_of(m, *t));
        for (const auto& n : t->layout)
            if (n.buffer) end(find_tab(m, n.buffer));
        each_viewer(m, t->id, [&](Client& o) {
            if (&o != &c && scrolls_along(o, *t)) fx.send(o, proto::Follow{t->id.v, e.of, 0, 0});
        });
    }

    // ── frames and buffers ──

    /// The tab's frames as a tree (a tab of one frame becomes a tree of one
    /// leaf: the buffer it shows), ready to be split.
    std::vector<FrameNode>& frames(Tab& root) {
        if (root.layout.empty()) root.layout = {FrameNode{root.id}};
        ensure_frame_ids(root);
        if (leaf_index(root.layout, root.focus_frame) < 0) {
            std::vector<std::uint32_t> ids;
            leaf_ids(root.layout, 0, ids);
            root.focus_frame = ids.front();
        }
        return root.layout;
    }

    /// After its frames changed: inline or composed, sizes, the reverse
    /// index, every terminal showing it repainted, the list told.
    void frames_changed(Tab& root) {
        normalize(m, root);
        if (is_split(root)) apply_layout(m, root, fx);
        else unsplit(m, root, fx);
        repaint(m, root, fx);
        m.dirty = m.layout_dirty = true;
    }

    void operator()(const proto::Split& sp) {
        Tab* root = current();
        Window* w = window();
        if (!root || !w) return;
        Tab* f = focused(m, *root);
        if (!f) return;
        // Too small to share: two shells and the border between them need 5 cells.
        {
            int room = sp.down ? c.size.rows : c.size.cols;
            if (is_split(*root)) {
                room = 0;  // (a frame laid out past the tab's edge: no room at all)
                for (const auto& fr : lay(*root).frames)
                    if (fr.frame == root->focus_frame) room = sp.down ? fr.h : fr.w;
            }
            if (room < 5) return;
        }
        // A new frame runs a new shell, in the focused frame's folder.
        if (!is_split(*root)) {
            each_viewer(m, root->id, [&](Client& o) { leaving_inline(m, o, *root); });  // (before it reflows into a frame)
            root->area = c.size;
        }
        auto& L = frames(*root);
        const int li = leaf_index(L, root->focus_frame);
        if (li < 0) return;
        Tab& p = create_tab(m, *w, f->size, tab_cwd(*f, true), sp.command, c, now, fx, false);
        p.split_of = root->id;
        root->owned.push_back(p.id);
        Tab* shown = &p;
        const FrameNode old = L[static_cast<std::size_t>(li)];
        L.push_back(old);
        FrameNode leaf{shown->id};
        leaf.frame = root->next_frame++;
        L.push_back(leaf);
        L[static_cast<std::size_t>(li)] = FrameNode{{}, !sp.down, 50, static_cast<int>(L.size()) - 2, static_cast<int>(L.size()) - 1};
        root->focus_frame = leaf.frame;
        root->zoom = false;
        frames_changed(*root);
    }


    void operator()(const proto::ShowNumbers& sn) {
        Tab* root = current();
        if (!root || !is_split(*root)) return;
        c.numbers_on = sn.on;
        if (!sn.on) {  // let go: the frames as they are (now, or -- mid-update -- on the next tick)
            if (c.synced) return resync(m, c, *root, true, fx);
            c.mirror = {};
            c.dirty = true;
            return;
        }
        if (c.mirror.canvas) {  // (it looks on, at another size)
            (void)toe::term::feed_output(*c.mirror.canvas, numbers_overlay(*root, c));
            c.dirty = true;
            return;
        }
        fx.output(c, "\x1b[?2026h\x1b[?25l" + numbers_overlay(*root, c) + "\x1b[?2026l");
    }

    void operator()(const proto::FocusFrame& fp) {
        Tab* root = current();
        if (!root || !is_split(*root)) return;
        if (fp.number > 0) {  // ⌃A w, then the frame's key label (as its title shows it)
            std::vector<std::uint32_t> order;
            leaf_ids(root->layout, 0, order);
            if (fp.number > order.size()) return;
            root->zoom = false;
            root->focus_frame = order[fp.number - 1];
            apply_layout(m, *root, fx);
            repaint(m, *root, fx);
            m.dirty = true;
            return;
        }
        root->zoom = false;
        const Laid l = lay(*root);
        const FrameRect* f = rect_of(l, root->focus_frame);
        if (!f) return;
        const FrameRect* best = nullptr;
        int best_d = 1 << 30;
        for (const auto& r : l.frames) {
            if (r.frame == f->frame) continue;
            const bool rows_meet = r.y < f->y + f->h && f->y < r.y + r.h, cols_meet = r.x < f->x + f->w && f->x < r.x + r.w;
            int d = -1;
            if (fp.dir == 0 && rows_meet && r.x + r.w <= f->x) d = f->x - (r.x + r.w);
            if (fp.dir == 1 && rows_meet && r.x >= f->x + f->w) d = r.x - (f->x + f->w);
            if (fp.dir == 2 && cols_meet && r.y + r.h <= f->y) d = f->y - (r.y + r.h);
            if (fp.dir == 3 && cols_meet && r.y >= f->y + f->h) d = r.y - (f->y + f->h);
            if (d >= 0 && d < best_d) best_d = d, best = &r;
        }
        if (best) root->focus_frame = best->frame;
        apply_layout(m, *root, fx);
        repaint(m, *root, fx);
        m.dirty = true;
    }

    /// ⌃A x: this frame closes, and its shell ends. The last frame closes the tab.
    void operator()(const proto::CloseFrame& cf) {
        Tab* root = current();
        if (!root) return;
        if (cf.tab) {  // the menu's ✕ on a frame row: that tab's frame `number`
            Tab* t = find_tab(m, TabId{cf.tab});
            if (!t || t->window != root->window || t->layout.empty()) return;  // (a tab of this window only)
            if (!is_split(*t)) return close_tab(m, *t, "was closed", fx);
            std::vector<std::uint32_t> ids;
            leaf_ids(t->layout, 0, ids);
            if (cf.number < 1 || cf.number > ids.size()) return;
            const std::uint32_t fid = ids[cf.number - 1u];
            const int li = leaf_index(t->layout, fid);
            if (li < 0) return;
            Tab* b = find_tab(m, t->layout[static_cast<std::size_t>(li)].buffer);
            if (!b) return drop_frame(m, *t, fid, fx);
            fx.cmds.emplace_back(Hangup{b->id});
            end_tab(m, b->id, "was closed", fx);
            return;
        }
        if (!is_split(*root)) return close_tab(m, *root, "was closed", fx);
        Tab* b = focused(m, *root);
        fx.cmds.emplace_back(Hangup{b->id});
        end_tab(m, b->id, "was closed", fx);
    }

    void operator()(const proto::ResizeFrame& rp) {
        // the nearest split around the focused pane that runs this way moves
        // its border this way, 5% at a time
        Tab* root = current();
        if (!root || !is_split(*root) || root->zoom || rp.dir > 3) return;
        auto& L = root->layout;
        std::vector<int> parent(L.size(), -1);
        for (int i = 0; i < static_cast<int>(L.size()); ++i)
            if (!L[static_cast<std::size_t>(i)].buffer) {
                parent[static_cast<std::size_t>(L[static_cast<std::size_t>(i)].a)] = i;
                parent[static_cast<std::size_t>(L[static_cast<std::size_t>(i)].b)] = i;
            }
        const bool across = rp.dir <= 1;
        for (int n = leaf_index(L, root->focus_frame); n >= 0;) {
            const int up = parent[static_cast<std::size_t>(n)];
            if (up < 0) return;
            FrameNode& nd = L[static_cast<std::size_t>(up)];
            if (nd.across == across) {
                const int step = (rp.dir == 1 || rp.dir == 3) ? 5 : -5;
                nd.pct = std::clamp(nd.pct + step, 5, 95);
                apply_layout(m, *root, fx);
                repaint(m, *root, fx);
                m.layout_dirty = true;
                return;
            }
            n = up;
        }
    }

    void operator()(const proto::ZoomFrame&) {
        Tab* root = current();
        if (!root || !is_split(*root)) return;
        root->zoom = !root->zoom;
        apply_layout(m, *root, fx);
        repaint(m, *root, fx);
        m.dirty = true;
    }

    void operator()(const proto::FrameMouse& pm) {
        Tab* root = current();
        if (!root || !is_split(*root)) return;
        const int x0 = cell_of(pm.x), y0 = cell_of(pm.y);
        const bool motion = pm.b & 32, wheel = (pm.b & 64) && !(pm.b & 128), press = !pm.release && !motion && !wheel;
        if (wheel || press) make_active(m, c, *root, fx);
        const Laid l = lay(*root);
        if (c.drag_node >= 0) {  // dragging a border: the split follows the mouse
            if (pm.release) {
                c.drag_node = -1;
                return;
            }
            if (!motion || c.drag_node >= static_cast<int>(l.area.size())) return;
            FrameNode& nd = root->layout[static_cast<std::size_t>(c.drag_node)];
            const auto& a = l.area[static_cast<std::size_t>(c.drag_node)];
            const int span = nd.across ? a[2] : a[3], off = nd.across ? x0 - a[0] : y0 - a[1];
            // the share that puts the border right under the mouse (rounded up:
            // the layout rounds down)
            const int pct = std::clamp(span > 1 ? (off * 100 + span - 2) / (span - 1) : 50, 5, 95);
            if (pct == nd.pct) return;
            nd.pct = pct;
            apply_layout(m, *root, fx);
            repaint(m, *root, fx);
            m.layout_dirty = true;
            return;
        }
        // a second left press in the same spot within 400 ms: a double click
        bool twice = false;
        if (press && (pm.b & 3) == 0) {
            twice = now - c.press_ms < 400 && std::abs(x0 - c.press_x) <= 1 && y0 == c.press_y;
            c.press_ms = twice ? 0 : now;
            c.press_x = x0;
            c.press_y = y0;
        }
        // a press on a frame's title (the line above it): that frame takes
        // the keys; twice, it fills the tab (and back)
        if (press && (pm.b & 3) == 0 && l.titled)
            for (const auto& fr : l.frames)
                if (y0 == fr.y - 1 && x0 >= fr.x && x0 < fr.x + fr.w) {
                    const bool zoom_it = twice && fr.frame == root->focus_frame;
                    if (fr.frame == root->focus_frame && !zoom_it) break;  // (a border's drag, below, if it's one)
                    root->focus_frame = fr.frame;
                    if (zoom_it) root->zoom = !root->zoom;
                    apply_layout(m, *root, fx);
                    repaint(m, *root, fx);
                    m.dirty = true;
                    return;
                }
        if (press && (pm.b & 3) == 0)
            for (const auto& b : l.borders)
                if (b.node >= 0 && (b.vertical ? (x0 == b.x && y0 >= b.y && y0 < b.y + b.len) : (y0 == b.y && x0 >= b.x && x0 < b.x + b.len))) {
                    if (twice) {  // double click on a border: even it out
                        root->layout[static_cast<std::size_t>(b.node)].pct = 50;
                        apply_layout(m, *root, fx);
                        repaint(m, *root, fx);
                        m.layout_dirty = true;
                        return;
                    }
                    c.drag_node = b.node;
                    return;
                }
        const FrameRect* r = nullptr;
        for (const auto& pr : l.frames)
            if (x0 >= pr.x && x0 < pr.x + pr.w && y0 >= pr.y && y0 < pr.y + pr.h) r = &pr;
        if (!r) return;
        Tab* p = find_tab(m, r->buffer);
        if (!p) return;
        // (a double click in a pane is the client's: it selects a word, as any terminal does; ⌃A z zooms)
        // a left press where the program doesn't take the mouse (or with shift): the
        // client selects there, inside this pane (it gets the keys too)
        const bool left_press = press && (pm.b & 3) == 0;
        const bool selects = left_press && (p->term()->screen.mouse_mode() == toe::term::Screen::MouseMode::off || (pm.b & 4));
        if (press && r->frame != root->focus_frame) {  // a click on another pane: it gets the keys (and sizes its shell)
            root->focus_frame = r->frame;
            apply_layout(m, *root, fx);
            repaint(m, *root, fx);
            m.dirty = true;
            if (selects) fx.send(c, proto::FrameSelect{r->x, r->y, r->w, r->h, pm.seq});
            return;
        }
        if (selects) {
            fx.send(c, proto::FrameSelect{r->x, r->y, r->w, r->h, pm.seq});
            return;
        }
        std::string bytes;
        {
            toe::MouseBuf mb;
            const auto enc = toe::encode_mouse({pm.b, x0 - r->x + 1, y0 - r->y + 1, pm.release}, p->term()->screen.mouse_context(), mb);
            bytes.assign(enc.data(), enc.size());
            if (bytes.empty() && wheel && p->term()->screen.on_alt_screen()) bytes = term::wheel_keys(*p->term(), pm.b & 1);  // less, man
        }
        if (!bytes.empty()) {
            fx.cmds.emplace_back(ToPty{p->id, std::move(bytes)});
            return;
        }
        if (wheel) {  // a shell: scroll this pane's history (it takes the focus)
            if (root->focus_frame != r->frame) {
                root->focus_frame = r->frame;
                apply_layout(m, *root, fx);
                repaint(m, *root, fx);
            }
            fx.send(c, proto::Wheel{(pm.b & 1) ? -3 : 3, r->buffer.v});
        }
    }

    void operator()(const proto::FrameWheel& pm) {
        Tab* root = current();
        if (!root || !is_split(*root)) {
            fx.send(c, proto::Wheel{pm.delta});
            return;
        }
        make_active(m, c, *root, fx);
        const Laid l = lay(*root);
        const int x0 = cell_of(pm.x), y0 = cell_of(pm.y);
        const FrameRect* r = nullptr;
        for (const auto& fr : l.frames)
            if (x0 >= fr.x && x0 < fr.x + fr.w && y0 >= fr.y && y0 < fr.y + fr.h) r = &fr;
        if (r && root->focus_frame != r->frame) {
            root->focus_frame = r->frame;
            apply_layout(m, *root, fx);
            repaint(m, *root, fx);
            m.dirty = true;
        }
        const Tab* at = focused(m, *root);
        fx.send(c, proto::Wheel{pm.delta, at ? at->id.v : 0});
    }

    void operator()(const proto::MoveTab& mv) {
        Tab* t = find_tab(m, TabId{mv.tab});
        Window* w = t ? find_window(m, t->window) : nullptr;
        if (!w) return;
        auto at = std::ranges::find(w->tabs, t->id);
        if (at == w->tabs.end()) return;
        w->tabs.erase(at);
        const std::size_t to = std::min<std::size_t>(mv.to, w->tabs.size());
        w->tabs.insert(w->tabs.begin() + static_cast<std::ptrdiff_t>(to), t->id);
        m.dirty = m.layout_dirty = true;
    }

    void operator()(const proto::Redraw&) {
        if (Tab* t = current()) {
            if (is_split(*t)) {
                c.mirror = {};
                if (c.synced) fx.output(c, composed(m, *t, c));
                else paint_mirror(m, c, *t, now, fx);
            } else {
                c.mirror = {};  // (its next picture is whole too)
                std::string lead = pictures_off(c);
                if (const int k = std::exchange(c.lead_scroll, 0); k > 0)  // (at the region's foot: it scrolls, up into the scrollback)
                    lead = "\x1b[" + std::to_string(c.size.rows) + ";1H" + std::string(static_cast<std::size_t>(k), '\n');
                if (c.synced) fx.output(c, lead + term::render_viewport(*shown_of(m, *t)->term(), c.size));
                else {
                    if (!lead.empty()) fx.output(c, std::move(lead));
                    paint_mirror(m, c, *t, now, fx);
                }
            }
        }
    }

    void operator()(const proto::Shutdown&) {
        m.shutting_down = true;
        for (auto& [id, _] : m.tabs) fx.cmds.emplace_back(Hangup{id});
        for (auto& [_, o] : m.clients) {
            fx.send(o, proto::Bye{"zero was stopped (zero kill-server) · every window closed", true});
            fx.cmds.emplace_back(DropClient{o.id});
            o.attach_mode = false;  // gone: no more listings for them
            o.window = {};
            o.tab = {};
        }
        m.tabs.clear();
        m.windows.clear();
        if (m.saving) {  // (after the write under way: never before it)
            fx.cmds.emplace_back(Persist{{}, true, false});
            m.save_again = true;
            m.quit_after = true;
            return;
        }
        fx.cmds.emplace_back(Persist{Server::save(m, now), true});  // `zero kill-server` closes them for good
        fx.cmds.push_back(Cmd::quit(0));
    }
};

/// Restarting: everyone's ready (or it's time): the hand-off. The terminals
/// are told nothing more -- their connections close with the exec, and
/// each comes back by itself (Restarting told it how).
Cmd finish_restart(Model& m, Fx& fx) {
    queue_handoff(m, fx);
    return fx.done();
}

}  // namespace

// ── update ────────────────────────────────────────────────────────────────

Cmd Server::update(Model& m, Accepted a) {
    Client c;
    c.id = a.id;
    m.clients.emplace(a.id, std::move(c));
    return Cmd::none();
}

/// Every terminal that owes itself a picture of its tab (it mirrors it at
/// another size, or looks on at a split) gets one: the tab as it is now. Not
/// one that hasn't taken the last yet (a slow link): it gets the newest when
/// it has, never a queue of old ones.
void paint_mirrors(Model& m, Fx& fx) {
    for (auto& [_, c] : m.clients) {
        if (c.behind) {
            // Stuck, in step, and only looking on (another is in use): it
            // mirrors from here, and the shell no longer waits for it.
            if (Tab* t = c.stuck && c.synced && c.attach_mode ? find_tab(m, c.tab) : nullptr; t && in_use(m, *t) != &c) {
                if (Tab& b = *shown_of(m, *t); !is_split(*t) && c.primary_valid && !c.mode_fullscreen && c.inline_buffer == b.id) note_shown(c, b);
                c.synced = false;
                c.dirty = true;
            }
            // (has it read what it was sent, now? The answer is a ClientLag)
            fx.cmds.emplace_back(ToClient{c.id, c.tab, {}, {}, c.attach_mode && !c.synced});
            continue;
        }
        if (!c.dirty) continue;
        if (Tab* t = c.synced ? nullptr : find_tab(m, c.tab); t && focused(m, *t) && focused(m, *t)->term()->screen.sync_active()) {
            const std::int64_t now = wall_ms();  // (a frame half drawn: its end paints it)
            if (c.mirror.held_ms == 0 || now < c.mirror.held_ms) c.mirror.held_ms = now;
            if (now - c.mirror.held_ms < kHalfDrawnMs) continue;
        }
        c.dirty = false;
        if (Tab* t = find_tab(m, c.tab)) {
            // (only the terminal in use lays the panes out: two sizes
            // taking turns would resize them back and forth forever)
            if (is_split(*t) && !c.wants_size && in_use(m, *t) == &c) resize_tab(m, *t, c.size, fx);
            if (!c.synced) paint_mirror(m, c, *t, wall_ms(), fx);
            else if (is_split(*t)) fx.output(c, composed(m, *t, c));  // (a picture to send again)
            else fx.output(c, pictures_off(c) + term::render_viewport(*shown_of(m, *t)->term(), c.size));
        }
    }
}

/// Terminal `c` mirrors a tab of its own size: in step with it again -- once
/// its output pauses. (In the middle of a flood it would be sent all it
/// missed, fall behind over that, and be sent it again.)
void rejoin(Model& m, Client& c, Tab& t, Fx& fx) {
    c.rejoin = false;
    if (c.synced || c.size != tab_size(m, t)) return;
    const std::int64_t quiet = wall_ms() - t.active_ms;
    if (quiet >= 0 && quiet < 100) c.rejoin = true;
    else resync(m, c, t, true, fx);
}

/// What terminal `c` is told as the server restarts: how it comes back.
proto::Restarting restarting(Model& m, const Client& c) {
    proto::Restarting r{m.restarting, false, 0};
    const Tab* t = find_tab(m, c.tab);
    const Window* w = find_window(m, c.window);
    if (!t || !w) return r;
    r.in_use = in_use(m, *t) == &c;
    if (const auto at = std::ranges::find(w->tabs, t->id); at != w->tabs.end()) r.tab_at = static_cast<std::uint16_t>(at - w->tabs.begin() + 1);
    return r;
}

Cmd Server::update(Model& m, FromClient f) {
    auto it = m.clients.find(f.id);
    if (it == m.clients.end()) return Cmd::none();
    Fx fx;
    if (!it->second.hello && !std::holds_alternative<proto::Hello>(f.msg)) return Cmd::none();
    // Using a terminal makes it the one in use (its window is the one you
    // worked in last, and it sizes the tab). Not: resizes, queries, repaints.
    const auto* fm = std::get_if<proto::FrameMouse>(&f.msg);
    if (std::holds_alternative<proto::Input>(f.msg) || std::holds_alternative<proto::Typed>(f.msg) ||
        std::holds_alternative<proto::Scroll>(f.msg) || std::holds_alternative<proto::FrameWheel>(f.msg) ||
        std::holds_alternative<proto::Use>(f.msg) || (fm && !fm->release && !(fm->b & 32)) ||
        std::holds_alternative<proto::SelectTab>(f.msg) || std::holds_alternative<proto::NewTab>(f.msg) ||
        std::holds_alternative<proto::NewWindow>(f.msg) || std::holds_alternative<proto::Open>(f.msg) ||
        std::holds_alternative<proto::Cycle>(f.msg) || std::holds_alternative<proto::Split>(f.msg) ||
        std::holds_alternative<proto::FocusFrame>(f.msg) || std::holds_alternative<proto::CloseFrame>(f.msg) ||
        std::holds_alternative<proto::ZoomFrame>(f.msg) || std::holds_alternative<proto::ResizeFrame>(f.msg)) {
        Client& c = it->second;
        if (c.follow) {  // (it's used: it stays on the tab it shows -- what's typed goes where it was typed)
            c.follow = {};
            c.follow_n = 0;
        }
        c.input_ms = std::max(f.now_ms, c.input_ms + 1);  // (strictly the latest, even within a millisecond)
        sit_at(m, c, fx);
        used_here(m, c);
        if (Window* w = c.window ? find_window(m, c.window) : nullptr; w && w->used != m.clock) {
            w->used = ++m.clock;  // you work here now: the window a bare `zero` brings back
            m.layout_dirty = true;
        }
    }
    std::visit(OnClient{m, it->second, fx, f.now_ms}, f.msg);
    if (it->second.attach_mode && it->second.input_ms > 0) {  // (used, or just opened: maybe on another window now)
        used_here(m, it->second);
        if (Tab* t = find_tab(m, it->second.tab)) t->input_ms = std::max(t->input_ms, it->second.input_ms);
    }
    // Anything but typing, resizing and queries can change what the tab bar shows.
    if (!std::holds_alternative<proto::Input>(f.msg) && !std::holds_alternative<proto::Resize>(f.msg) &&
        !std::holds_alternative<proto::List>(f.msg) && !std::holds_alternative<proto::Redraw>(f.msg) &&
        !std::holds_alternative<proto::Watch>(f.msg) && !std::holds_alternative<proto::Scroll>(f.msg) &&
        !std::holds_alternative<proto::SetMode>(f.msg) && !std::holds_alternative<proto::FrameMouse>(f.msg) &&
        !std::holds_alternative<proto::ResizeFrame>(f.msg) && !std::holds_alternative<proto::WantDirect>(f.msg) &&
        !std::holds_alternative<proto::Typed>(f.msg) && !std::holds_alternative<proto::Look>(f.msg) &&
        !std::holds_alternative<proto::Pixels>(f.msg) && !std::holds_alternative<proto::PictureLost>(f.msg) &&
        !std::holds_alternative<proto::Colors>(f.msg) && !std::holds_alternative<proto::ClipReply>(f.msg) &&
        !std::holds_alternative<proto::ScrollEnd>(f.msg))
        m.dirty = m.layout_dirty = true;
    // (a terminal this one just made a mirror -- it took the size -- shows so
    // with the news of it, in one frame: not its bar first and its rows a tick
    // later. Otherwise mirrors keep their pace: Tick.)
    if (std::exchange(m.mirrors_made, false)) paint_mirrors(m, fx);
    // (it came while the server was waiting to restart: it's told as the others
    // were, and comes back in place with them)
    if (std::holds_alternative<proto::Hello>(f.msg) && it->second.attach_mode && it->second.input_ms > 0) sit_at(m, it->second, fx);
    if (std::holds_alternative<proto::Hello>(f.msg) && it->second.attach_mode && !m.restarting.empty() && !m.handed) {
        it->second.restart_ready = false;
        fx.send(it->second, restarting(m, it->second));
    }
    tell_places(m, f.now_ms, fx);
    tell_sizing(m, fx);
    return fx.done();
}

/// A terminal hasn't read what it was sent when more comes, or has again; or
/// it is stuck. A mirror that is behind gets its next picture when it has
/// read the last. One in step that is stuck and only looks on (another is in
/// use) mirrors from here, and the shell no longer waits for it (it would for
/// a terminal in step: every byte is owed to that one). Caught up, it gets
/// the tab as it is now -- and, the tab's size its own, what it missed into
/// its scrollback, in step again.
Cmd Server::update(Model& m, ClientLag l) {
    const auto it = m.clients.find(l.id);
    if (it == m.clients.end()) return Cmd::none();
    Client& c = it->second;
    c.behind = l.behind;
    c.stuck = l.stuck;
    Tab* t = c.attach_mode ? find_tab(m, c.tab) : nullptr;
    if (!t) return Cmd::none();
    Fx fx;
    if (l.behind) {
        if (l.stuck) paint_mirrors(m, fx);  // (now, not a tick later: a shell may be waiting for it)
    } else if (!c.synced) {
        c.dirty = true;
        rejoin(m, c, *t, fx);
    }
    return fx.done();
}

Cmd Server::update(Model& m, ClientGone g) {
    WindowId wid{};
    if (const auto it = m.clients.find(g.id); it != m.clients.end() && it->second.attach_mode) wid = it->second.window;
    m.clients.erase(g.id);
    Fx fx;
    std::erase_if(m.clip_asked, [&](const auto& kv) {  // (asked, and gone without a word)
        if (kv.second.client != g.id) return false;
        refuse_clip(kv.second, {}, fx);
        return true;
    });
    for (auto& [_, t] : m.tabs) {
        if (t.live_by == g.id) {  // (Live view: those that followed it stay there -- one of them says where that is)
            t.live_by = {};
            for (const auto& [_, o] : m.clients)
                if (o.live_view && o.readings.contains(t.id.v) && root_of(m, t) && o.tab == root_of(m, t)->id) t.live_by = o.id;
        }
        // (what it had of each tab: no one to send the rest to)
        if (t.term_) {
            toe::term::drop_mark(*t.term_, g.id.v);
            toe::term::drop_mark(*t.term_, reading_mark(g.id));
        }
    }
    if (Window* w = find_window(m, wid); w && clients_of(m, wid) == 0) w->left_ms = wall_ms();
    m.dirty = m.layout_dirty = true;
    tell_sizing(m, fx);  // (its tabs keep the size they had there; the others still mirror)
    return fx.done();
}

Cmd Server::update(Model& m, PtyData d) {
    Tab* t = find_tab(m, d.id);
    if (!t) return Cmd::none();
    Fx fx;
    fx.source = d.id;
    t->active_ms = d.now_ms;
    mark_stale(m, *t);  // (its saved output is older now: repainted a slice at a time)
    toe::term::Model& tm = *t->term();
    const std::string title_before = tm.title;

    Tab* const home = root_of(m, *t);  // (null: an orphan, shown nowhere)
    Tab* root = home ? home : t;
    root->active_ms = d.now_ms;
    // watched: some terminal shows its home tab, and so it
    const bool watched = home && viewers_of(m, home->id) > 0 && (is_split(*home) ? shows_buffer(*home, t->id) : shown_of(m, *home) == t);
    if (!watched && d.now_ms - root->left_ms > 1000) root->unseen_ms = d.now_ms;
    // a zero inside this tab (over ssh, say) says hello and goodbye: the last
    // word wins, and one a read cut in two is heard when its rest comes
    {
        int word = -1;
        if (!t->zero_cut.empty()) {
            t->zero_cut.append(d.bytes, 0, kZeroOff.size());
            word = zero_word(t->zero_cut);
            t->zero_cut = d.bytes.size() < kZeroOff.size() ? std::string(cut_zero_word(t->zero_cut)) : std::string{};
        }
        if (t->zero_cut.empty()) t->zero_cut = cut_zero_word(d.bytes);
        if (d.bytes.find("\x1b]7777;zero;") != std::string::npos)
            if (const int w = zero_word(d.bytes); w >= 0) word = w;
        if (word >= 0 && (word == 1) != root->nested) {
            root->nested = word == 1;
            root->nested_by = t->id;
            root->nested_ms = d.now_ms;
            m.dirty = true;
        }
    }
    tm.screen.set_cell_size(m.cell_w, m.cell_h);
    tm.screen.set_graphics_quota(kPictureBytes);
    const auto history_before = tm.screen.history_rows();
    const bool in_sync_before = tm.screen.sync_active();
    for (auto& cmd : toe::term::feed_output(tm, d.bytes, d.now_ms)) {
        if (auto* w = std::get_if<toe::WriteChild>(&cmd)) {
            // (an image's answer is the terminal's -- it's the one showing it,
            // and the command went through to it untouched. In a split tab the
            // terminal never sees the command: the server's emulator answers, for
            // a terminal that will show the picture -- or the program would think
            // there's no graphics at all)
            if (w->bytes.starts_with("\x1b_G") &&
                !(is_split(*root) && std::ranges::any_of(m.clients, [](const auto& kv) { return kv.second.attach_mode && kv.second.pics.kitty; })))
                continue;
            // (a title read back is the program's own words, typed at whatever
            // reads this terminal next -- your shell, after a `cat` of the wrong
            // file. The question is answered, with no title in it: what xterm
            // and kitty say unless you allow more)
            if (w->bytes.starts_with("\x1b]l") || w->bytes.starts_with("\x1b]L")) w->bytes = w->bytes.substr(0, 3) + "\x1b\\";
            // (and no answer of any kind carries an Enter: none has a use for one)
            if (w->bytes.find_first_of("\r\n") != std::string::npos) continue;
            fx.cmds.emplace_back(ToPty{t->id, std::move(w->bytes)});
        } else if (auto* clip = std::get_if<toe::SetClipboard>(&cmd)) {
            if (const Client* c = clip_of(m, *t); c && clip->text.size() <= (60u << 20))
                fx.send(*c, proto::ClipPut{0, clip->primary, {{"text/plain", std::move(clip->text)}}, {}, {}, {}});
        } else if (auto* read = std::get_if<toe::ClipboardRead>(&cmd)) {
            ask_clip(m, *t, std::move(*read), fx);
        } else if (auto* write = std::get_if<toe::ClipboardWrite>(&cmd)) {
            put_clip(m, *t, std::move(*write), fx);
        } else if (const auto* note = std::get_if<toe::Notify>(&cmd); note && !note->close && (!watched || is_split(*root))) {
            // (a tab of one frame: your terminal has it from the program itself)
            const std::string text = note->body.empty() || note->title.empty() ? note->title + note->body : note->title + ": " + note->body;
            for (auto& [_, c] : m.clients)
                if (c.attach_mode && !text.empty()) fx.notice(c, proto::Level::success, where(m, *t), text);
        } else if (std::holds_alternative<toe::RingBell>(cmd) && !watched && !root->bell) {
            root->bell = true;
            touched(m, *root);
            m.layout_dirty = true;
            for (auto& [_, c] : m.clients)
                if (c.attach_mode) fx.notice(c, proto::Level::warning, where(m, *t), "! bell in " + where(m, *t));
        }
    }
    // Its history cleared (the sequence cut in two by a read: it is less than it was)
    if (d.bytes.find("\x1b[3J") != std::string::npos || (!tm.screen.on_alt_screen() && tm.screen.history_rows() * 2 < history_before)) {
        ++t->wipes;
        t->wiped_ms = d.now_ms;
        t->wiped_in_sync = tm.screen.sync_active() || d.bytes.find("\x1b[?2026l") != std::string::npos;
        if (const std::int64_t took = d.now_ms - t->resized_ms; took >= 0 && took < kReprintMs) t->reprint_ms = std::max<std::int64_t>(took, 1);
    }
    // A shell started again after a restart: once its prompt is up (it ends
    // a write without a newline, the cursor past column 0), what ran before
    // is typed there -- not run. ↵ is yours.
    if (!t->retype.empty() && !d.bytes.empty() && d.bytes.back() != '\n' && tm.screen.cursor().col.v > 0 && !tm.screen.on_alt_screen())
        fx.cmds.emplace_back(ToPty{t->id, std::exchange(t->retype, {})});
    // Background activity and title changes show on the tab bar; an open
    // panel shows the screens it looks at live. Just this tab goes out.
    const bool previews = std::ranges::any_of(m.clients, [](const auto& kv) { return kv.second.attach_mode && kv.second.watching; });
    if (!watched || tm.title != title_before || previews) touched(m, *root);
    m.screen_dirty = true;

    // A command finished while nobody was watching: say so, wherever they are.
    if (const auto* b = tm.commands.last_completed(); b && b->id != t->seen_command) {
        t->seen_command = b->id;
        if (!watched) {  // the tab's ✓ / ✗ on the bar
            root->done = b->succeeded() ? 1 : 2;
            touched(m, *root);
        }
        if (!watched && b->duration_ms() >= 3000) {
            const std::string cmd = typed_line(*b, tm.screen, 48);
            const bool ok = b->succeeded();
            const std::string text = (cmd.empty() ? std::string("command") : "`" + cmd + "`") +
                                     (ok ? " finished" : " failed (exit " + std::to_string(b->exit_code.value_or(-1)) + ")") +
                                     " in " + where(m, *t) + " after " + human_ms(b->duration_ms());
            for (auto& [_, c] : m.clients)
                if (c.attach_mode) fx.notice(c, ok ? proto::Level::success : proto::Level::error, where(m, *t), text);
        }
    }

    const bool alt = tm.screen.on_alt_screen();
    // Its home tab's terminals hear it. Several frames: the rows it changed,
    // in its frame's rectangle. One frame: the bytes themselves, straight
    // through.
    if (!home) return fx.done();
    Tab& h = *home;
    // (a view that waited for its history to be printed anew: it is there)
    if (t->wiped_in_sync && !tm.screen.sync_active() && (in_sync_before || t->wiped_ms == d.now_ms))
        for (auto& [_, c] : m.clients)
            if (c.tab == h.id && !c.scroll_waits.empty())
                for (const auto& [_, sc] : std::exchange(c.scroll_waits, {})) OnClient{m, c, fx, d.now_ms}.show_history(sc);
    // One that only looks on sees it now -- a key's echo as soon as the one it
    // was typed in -- and while more comes, a picture a tick: as it is then.
    const auto looks_on = [&](Client& c) {
        c.dirty = true;
        if (!tm.screen.sync_active() && c.mirror.of == h.id) follow_cursor(m, c, h, d.now_ms);  // (where it was between two pictures counts)
        if (!c.behind && !c.stuck && !tm.screen.sync_active() && d.now_ms - c.mirror.at_ms >= kMirrorMs) paint_mirror(m, c, h, d.now_ms, fx);
    };
    if (is_split(h)) {
        if (shows_buffer(h, t->id))
            each_viewer(m, h.id, [&](Client& c) {
                if (!c.synced) looks_on(c);
                else fx.output(c, frame_update(m, h, *t, c));
            });
        return fx.done();
    }
    if (shown_of(m, h) == t)
        each_viewer(m, h.id, [&](Client& c) {
            if (!c.synced) {
                looks_on(c);
            } else if (!c.primary_valid && !alt) {
                // Attached while a full-screen program ran, so this terminal never
                // got the primary screen. The program just left: send it now.
                resync(m, c, h, true, fx);
            } else {
                std::string out;
                c.filter->feed(d.bytes, out);
                fx.output(c, std::move(out));
            }
        });
    return fx.done();
}

Cmd Server::update(Model& m, PtyClosed p) {
    Fx fx;
    m.dirty = m.layout_dirty = true;
    if (m.tabs.size() == 1 && find_tab(m, p.id)) std::fprintf(stderr, "zero: the last tab's shell exited\n");
    end_tab(m, p.id, "exited", fx);
    tell_sizing(m, fx);
    return fx.done();
}

Cmd Server::update(Model& m, Spawned s) {
    if (Tab* t = find_tab(m, s.id)) t->pid = s.pid;
    return Cmd::none();
}

Cmd Server::update(Model& m, SpawnFailed f) {
    Fx fx;
    std::fprintf(stderr, "zero: couldn't start a shell: %s\n", f.why.c_str());  // (at a restart nobody's attached to be told)
    each_viewer(m, f.id, [&](Client& c) { fx.notice(c, proto::Level::error, "", "couldn't start shell: " + f.why); });
    end_tab(m, f.id, "failed to start", fx);
    return fx.done();
}

Cmd Server::update(Model& m, Foreground f) {
    if (Tab* t = find_tab(m, f.id)) {
        if (t->program != f.program) m.dirty = m.layout_dirty = true;  // the tab's label may change
        t->program = std::move(f.program);
        if (!f.cwd.empty() && f.cwd != t->cwd) {
            t->cwd = std::move(f.cwd);
            m.dirty = m.layout_dirty = true;
        }
    }
    return Cmd::none();
}

Cmd Server::update(Model& m, Tick) {
    Fx fx;
    const std::int64_t now = wall_ms();
    // tabs came or went: each tab's share of the history budget follows, a few tabs a tick
    if (m.history_for != m.tabs.size()) retarget_history(m);
    recap_some(m);
    if (!m.restarting.empty() && !m.handed) {  // restarting: when everyone's ready, or it's time
        bool ready = true;
        for (const auto& [_, c] : m.clients) ready = ready && c.restart_ready;
        if (ready || now >= m.restart_deadline) return finish_restart(m, fx);
    }
    if (m.resuming > 0 && now >= m.resume_deadline) {  // (a terminal that didn't come back: the shells go on without it)
        m.resuming = 0;
        fx.cmds.emplace_back(HoldPtys{false});
    }
    for (auto& [_, c] : m.clients) {
        if (c.follow && now - c.follow_at >= kFollowMs) settle_follow(m, c, fx);
        for (const auto& [_, sc] : std::exchange(c.scroll_waits, {})) OnClient{m, c, fx, now}.show_history(sc);
        Tab* t = c.attach_mode && (c.rejoin || c.wants_size) ? find_tab(m, c.tab) : nullptr;
        if (!t) {
            c.rejoin = c.wants_size = false;
            continue;
        }
        if (c.rejoin && !c.behind) rejoin(m, c, *t, fx);
        // it was typed in while another terminal was: that one paused (or it was used since)
        if (c.wants_size && in_use(m, *t) != &c) c.wants_size = false;
        if (c.wants_size && !taken(m, c, *t, now, kPauseMs)) {
            t->turns = 0;
            make_active(m, c, *t, fx);
        }
    }
    paint_mirrors(m, fx);
    tell_places(m, now, fx);
    tell_sizing(m, fx);
    return fx.done();
}

Cmd Server::update(Model& m, Push) {
    if (!m.dirty && m.changed.empty()) return Cmd::none();
    Fx fx;
    if (m.dirty) {  // the list itself changed: all of it, once per kind of terminal
        std::optional<proto::Windows> plain;
        for (auto& [_, c] : m.clients) {
            if (!c.attach_mode || !c.hello) continue;
            if (c.watching) {
                fx.send(c, listing(m, true, watched_window(c)));  // (previews: just the window it's looking at)
                continue;
            }
            if (!plain) plain = listing(m, false);
            fx.send(c, *plain);
        }
    } else {  // a few tabs' activity: just them -- O(what changed), however many tabs there are
        std::optional<proto::TabsChanged> plain;
        for (auto& [_, c] : m.clients) {
            if (!c.attach_mode || !c.hello) continue;
            if (c.watching) {
                fx.send(c, changed_tabs(m, c));
                continue;
            }
            if (!plain) plain = changed_tabs(m, c);
            fx.send(c, *plain);
        }
    }
    m.dirty = false;
    for (const TabId id : m.changed)
        if (Tab* t = find_tab(m, id)) t->queued = false;
    m.changed.clear();
    return fx.done();
}

// ── saving and restoring ──────────────────────────────────────────────────
//
// The server writes its windows, their tabs (name, folder, command, size)
// and each tab's recent output to disk as they change: the layout within a
// second, screens at most every ten. When it starts again -- after a
// reboot, a crash, a `kill -9` -- it rebuilds every window: each tab gets a
// fresh shell in the same folder, under the output it had.

constexpr int kSavedLines = 2000;   // per tab, while there are few
constexpr int kSavedBudget = 120'000;  // ...every tab's together: many tabs save fewer lines each
constexpr std::uint32_t kScreenEvery = 10;  // seconds between screen-only saves
/// A save repaints tabs that changed for at most this long (the rest keep
/// what they saved last, and catch up on the next saves): a save never
/// stalls the server, however many busy tabs there are.
constexpr std::int64_t kSavePaintUs = 1000;

int saved_lines_for(std::size_t tabs) { return std::clamp(kSavedBudget / static_cast<int>(std::max<std::size_t>(tabs, 1)), 300, kSavedLines); }

namespace {
/// The model as saved state; `order` gets each saved tab's id, in the order
/// they're saved (window by window). `full` (a hand-off): each tab's screen
/// as text, for an older zero -- a newer one takes the tab packed whole
/// (Server::handoff). Not full: each tab's output as SaveSlice last packed
/// it, handed over in `screens` (its text) and `packs` (shared, never
/// copied) -- the screens in `st` stay empty.
proto::Saved saved_state(const Server::Model& m, std::int64_t now_ms, std::vector<TabId>* order = nullptr, bool full = false,
                         proto::SavedRecency* recent = nullptr, std::vector<maya::shared<std::string>>* screens = nullptr,
                         std::vector<maya::shared<std::string>>* packs = nullptr) {
    proto::Saved st;
    st.saved_ms = now_ms;
    static const maya::shared<std::string> none = maya::shared<std::string>::make();
    for (const auto& [wid, w] : m.windows) {
        proto::SavedWindow sw;
        std::vector<std::string> running;  // (per saved tab, as sw.tabs)
        sw.name = w.name;
        for (std::size_t i = 0; i < w.tabs.size(); ++i) {
            const auto it = m.tabs.find(w.tabs[i]);
            if (it == m.tabs.end()) continue;
            const Tab& t = it->second;
            if (t.id == w.active) sw.active = static_cast<std::uint32_t>(sw.tabs.size());
            if (sw.term.empty()) sw.term = t.term_name, sw.colorterm = kColorterm;
            const auto saved = [&](const Tab& x, std::int32_t pane_of) {
                proto::SavedTab stab;
                stab.pane_of = pane_of;
                stab.name = x.name;
                // where the shell is now (a shell without OSC 7 never told us
                // about its last `cd`); what we know, if it's gone
                stab.cwd = x.working_dir().empty() ? sys::process_cwd(x.pid) : tab_cwd(x, true);
                if (stab.cwd.empty()) stab.cwd = tab_cwd(x, true);
                stab.command = x.command;
                stab.size = x.size;
                if (full) {
                    // (not put back yet: its text as it came, or none -- a pack is no text)
                    if (!x.unfed) stab.screen = term::transcript(*x.term(), x.peek().screen.size().rows);
                    else if (!toe::term::is_packed(*x.unfed->screen)) stab.screen = *x.unfed->screen;
                } else if (screens) {
                    screens->push_back(x.saved_screen ? *x.saved_screen : none);  // (shared: not a byte copied)
                    if (packs) packs->push_back(x.saved_pack ? *x.saved_pack : none);
                } else if (x.saved_screen) {
                    stab.screen = **x.saved_screen;
                }
                if (order) order->push_back(x.id);
                return stab;
            };
            const std::int32_t at = static_cast<std::int32_t>(sw.tabs.size());
            sw.tabs.push_back(saved(t, -1));
            if (recent) running.push_back(running_in(t));
            // the buffers it owns follow it -- shown in its frames or put
            // away, every one (a buffer nobody shows still runs, and comes back)
            for (const TabId p : t.owned)
                if (const auto pit = m.tabs.find(p); pit != m.tabs.end()) {
                    sw.tabs.push_back(saved(pit->second, at));
                    if (recent) running.push_back(running_in(pit->second));
                }
        }
        if (!sw.tabs.empty()) {
            st.windows.push_back(std::move(sw));
            if (recent) recent->windows.push_back({w.used, w.places, std::move(running)});
        }
    }
    // Each tab's frames, once every buffer has its place: "#k" a buffer of
    // this window (its index in the list), "@w.k" one of window w's.
    std::map<TabId, std::pair<int, int>> place;  // buffer -> (saved window, index)
    {
        int wi = 0;
        std::size_t nth = 0;
        for (const auto& [wid, w] : m.windows) {
            int k = 0;
            for (const TabId tid : w.tabs)
                if (const auto it = m.tabs.find(tid); it != m.tabs.end()) {
                    place[tid] = {wi, k++};
                    for (const TabId p : it->second.owned)
                        if (m.tabs.contains(p)) place[p] = {wi, k++};
                }
            if (k > 0) ++wi;
            nth += static_cast<std::size_t>(k);
        }
        (void)nth;
    }
    int wi = 0;
    for (const auto& [wid, w] : m.windows) {
        bool any = false;
        for (const TabId tid : w.tabs) {
            const auto it = m.tabs.find(tid);
            if (it == m.tabs.end()) continue;
            any = true;
            const Tab& t = it->second;
            if (t.layout.empty()) continue;
            std::string lay;
            bool ok = true;
            const auto enc = [&](auto&& self, int n) -> void {
                const FrameNode& nd = t.layout[static_cast<std::size_t>(n)];
                if (nd.buffer) {
                    const auto pl = place.find(nd.buffer);
                    if (pl == place.end()) return void(ok = false);
                    lay += pl->second.first == wi ? "#" + std::to_string(pl->second.second)
                                                  : "@" + std::to_string(pl->second.first) + "." + std::to_string(pl->second.second);
                    return;
                }
                lay += std::string(nd.across ? "|" : "-") + std::to_string(nd.pct) + "(";
                self(self, nd.a);
                lay += ",";
                self(self, nd.b);
                lay += ")";
            };
            enc(enc, 0);
            if (ok) st.windows[static_cast<std::size_t>(wi)].tabs[static_cast<std::size_t>(place[t.id].second)].layout = lay;
        }
        if (any) ++wi;
    }
    return st;
}
}  // namespace

handoff::State Server::handoff(const Model& m) {
    std::vector<TabId> order;
    proto::SavedRecency rec;
    const proto::Saved st = saved_state(m, 0, &order, true, &rec);
    handoff::State h;
    std::size_t nth = 0;
    for (std::size_t k = 0; k < st.windows.size(); ++k) {
        const auto& sw = st.windows[k];
        handoff::Window& w = h.windows.emplace_back();
        w.name = sw.name;
        w.term = sw.term;
        w.colorterm = sw.colorterm;
        w.active = sw.active;
        w.recent = rec.windows[k];
        const std::size_t first = nth;
        for (const auto& stab : sw.tabs) {
            handoff::Tab& t = w.tabs.emplace_back();
            t.saved = stab;
            const TabId id = order[nth++];
            t.id = id.v;
            const auto it = m.tabs.find(id);
            if (it == m.tabs.end()) continue;
            const Tab& x = it->second;
            t.pid = x.pid;
            // The tab whole, as toe's own cells -- packed, not painted: no
            // parser at the other end either. One not put back since the last
            // restart passes on as it came (no work at all), unless it waits
            // on something for the screen (a fresh shell's place, a line under it).
            if (x.unfed && !x.unfed->fresh && x.unfed->after.empty()) {
                if (toe::term::is_packed(*x.unfed->screen)) t.packed = *x.unfed->screen;
            } else if (const toe::term::Model& tm = *x.term(); !tm.screen.on_alt_screen() &&
                                                               x.transcript.missing(tm, tm.screen.history_rows()) * 4 <= static_cast<std::size_t>(tm.screen.history_rows())) {
                // its rows, packed as they scrolled in: what came since, then all
                // of them together -- the history isn't encoded again here
                const int all = tm.screen.history_rows();
                (void)x.transcript.update(tm, all, std::numeric_limits<int>::max());
                t.packed = x.transcript.pack(tm, all);
            } else {
                // (a full-screen program: the screen under it too; or not cached
                // yet -- toe packs straight from its storage, faster than the cache fills)
                t.packed = toe::term::pack(tm);
            }
            // everything else the tab knows, so nothing is lost in an upgrade
            // (a tab not put back: what it'll have, as it waits)
            const bool waiting = x.unfed && x.unfed->blocks;
            static const std::deque<toe::term::CommandBlock> no_blocks;
            for (const auto& b : waiting ? *x.unfed->blocks : x.unfed ? no_blocks : x.peek().commands.blocks()) {
                t.blocks += std::to_string(b.id) + ' ' + std::to_string(b.prompt_row) + ' ' + std::to_string(b.input_row) + ' ' +
                            std::to_string(b.output_row) + ' ' + std::to_string(b.end_row) + ' ' + std::to_string(b.input_col) + ' ' +
                            std::to_string(b.exit_code ? *b.exit_code : -999) + ' ' + std::to_string(b.start_ms) + ' ' +
                            std::to_string(b.end_ms) + '|';
                for (const char ch : b.cwd) t.blocks += ch == '\n' ? ' ' : ch;
                t.blocks += '\n';
            }
            t.zone = static_cast<std::uint8_t>(waiting ? x.unfed->zone : x.peek().commands.zone());
            t.osc7 = x.working_dir();
            t.program = x.program;
            t.created_ms = x.created_ms;
            t.active_ms = x.active_ms;
            t.unseen_ms = x.unseen_ms;
            t.left_ms = x.left_ms;
            t.bell = x.bell;
            t.done = x.done;
            t.zoom = x.zoom;
            t.seen_command = x.seen_command;
            t.area = x.area;
            // the focused frame: its place among the tab's frames (it may show any buffer)
            if (!x.split_of && !x.layout.empty()) {
                std::vector<std::uint32_t> f;
                leaf_ids(x.layout, 0, f);
                if (const auto at = std::ranges::find(f, x.focus_frame); at != f.end()) t.focus_leaf = static_cast<std::int32_t>(at - f.begin());
            }
            const auto focus_shows = [&](const Tab& root, TabId b) {
                const int li = leaf_index(root.layout, root.focus_frame);
                return li >= 0 && root.layout[static_cast<std::size_t>(li)].buffer == b;
            };
            if (x.split_of) {
                if (const Tab* root = find_tab(const_cast<Model&>(m), x.split_of); root && focus_shows(*root, x.id)) t.focused = 1;
            } else if (is_split(x) && focus_shows(x, x.id)) {
                t.focused = 1;
            }
        }
        if (const auto wit = m.windows.find(sw.tabs.empty() ? WindowId{} : m.tabs.at(order[first]).window); wit != m.windows.end()) {
            const Window& win = wit->second;
            w.created_ms = win.created_ms;
            w.left_ms = win.left_ms;
            for (const auto& [_, c] : m.clients)  // (filled in at finish_restart: who's coming back where)
                w.awaited += c.attach_mode && c.hello && c.restart_ready && c.window == win.id;
            for (std::size_t j = first; j < nth; ++j)
                if (order[j] == win.previous) w.previous = static_cast<std::int32_t>(j - first);
        }
    }
    return h;
}

std::pair<Server::Model, Server::Cmd> Server::adopt(handoff::State h, std::int64_t now_ms) {
    proto::Saved st;
    proto::SavedRecency rec;
    std::vector<Adopted> live;
    std::vector<std::string> packs;  // (each tab whole, toe-packed: no parsing)
    std::vector<const handoff::Tab*> carried;  // (in the order from_saved makes them)
    for (auto& w : h.windows) {
        proto::SavedWindow& sw = st.windows.emplace_back();
        sw.name = w.name;
        sw.term = w.term;
        sw.colorterm = w.colorterm;
        sw.active = w.active;
        rec.windows.push_back(w.recent);
        for (auto& t : w.tabs) {
            sw.tabs.push_back(t.saved);
            live.push_back({t.fd, t.pid, t.pending});
            packs.push_back(std::move(t.packed));  // (moved: a hand-off's packs are megabytes)
            carried.push_back(&t);
        }
    }
    std::vector<TabId> made;
    auto [m, cmd] = from_saved(st, live, now_ms, &rec, &made, &packs);
    // Terminals coming back in place: each window's shells' output waits for
    // its own -- only those (the rest go on at once), and each goes on the
    // moment its terminal is back. From a zero that didn't say which window
    // (resuming, but no `awaited`): all of them, as it did.
    if (h.resuming > 0) {
        m.resuming = h.resuming;
        m.resume_deadline = wall_ms() + 3000;
        bool any_said = false;
        for (const auto& w : h.windows) any_said = any_said || w.awaited > 0;
        std::vector<TabId> hold;
        std::size_t k = 0;
        for (const auto& w : h.windows) {
            const std::size_t first = k;
            k += w.tabs.size();
            if (!any_said || w.awaited <= 0 || first >= made.size()) continue;
            if (Tab* t0 = find_tab(m, made[first])) {
                if (Window* win = find_window(m, t0->window)) win->awaited = w.awaited;
                for (std::size_t j = first; j < k && j < made.size(); ++j) hold.push_back(made[j]);
            }
        }
        if (!any_said) hold.clear();  // (an empty list: every shell)
        if (any_said && hold.empty()) m.resuming = 0;  // nobody to wait for
        else cmd = Cmd::batch(std::move(cmd), Cmd{HoldPtys{true, std::move(hold)}});
    }
    // what the saved state doesn't hold, put back: each tab as it was
    for (std::size_t k = 0; k < made.size() && k < carried.size(); ++k) {
        Tab* t = find_tab(m, made[k]);
        if (!t) continue;
        const handoff::Tab& c = *carried[k];
        if (!c.blocks.empty()) {
            std::deque<toe::term::CommandBlock> blocks;
            std::string_view rest = c.blocks;
            while (!rest.empty()) {
                const auto nl = rest.find('\n');
                const std::string_view line = rest.substr(0, nl);
                rest = nl == std::string_view::npos ? std::string_view{} : rest.substr(nl + 1);
                const auto bar = line.find('|');
                if (bar == std::string_view::npos) continue;
                toe::term::CommandBlock b;
                long long v[9] = {};
                std::size_t at = 0;
                bool ok = true;
                for (long long& x : v) {
                    while (at < bar && line[at] == ' ') ++at;
                    const auto r = std::from_chars(line.data() + at, line.data() + bar, x);
                    if (r.ec != std::errc{}) { ok = false; break; }
                    at = static_cast<std::size_t>(r.ptr - line.data());
                }
                if (!ok) continue;
                b.id = static_cast<std::uint64_t>(v[0]);
                b.prompt_row = v[1], b.input_row = v[2], b.output_row = v[3], b.end_row = v[4];
                b.input_col = static_cast<std::int32_t>(v[5]);
                if (v[6] != -999) b.exit_code = static_cast<int>(v[6]);
                b.start_ms = v[7], b.end_ms = v[8];
                b.cwd = std::string(line.substr(bar + 1));
                blocks.push_back(std::move(b));
            }
            // (with its screen, put back on first use: they're about its rows)
            const auto zone = static_cast<toe::term::ShellZone>(std::min<int>(c.zone, 3));
            if (t->unfed) t->unfed->blocks = std::move(blocks), t->unfed->zone = zone;
            else t->term()->commands.restore(std::move(blocks), zone);
        }
        if (!c.osc7.empty()) {
            if (t->unfed) t->unfed->working_dir = c.osc7;
            else t->term()->working_dir = c.osc7;
        }
        if (!c.program.empty()) t->program = c.program;
        if (c.created_ms) t->created_ms = c.created_ms;
        if (c.active_ms) t->active_ms = c.active_ms;
        t->unseen_ms = c.unseen_ms;
        t->left_ms = c.left_ms;
        t->bell = c.bell;
        t->done = c.done;
        t->seen_command = c.seen_command;
        if (!t->layout.empty()) {
            t->zoom = c.zoom && is_split(*t);
            if (c.area.cols >= 2 && c.area.rows >= 2) t->area = c.area;
        }
        const auto focus_on = [](Tab& root, TabId b) {
            ensure_frame_ids(root);
            for (const auto& n : root.layout)
                if (n.buffer == b) return void(root.focus_frame = n.frame);
        };
        if (c.focus_leaf >= 0 && !t->split_of && !t->layout.empty()) {
            ensure_frame_ids(*t);
            std::vector<std::uint32_t> f;
            leaf_ids(t->layout, 0, f);
            if (static_cast<std::size_t>(c.focus_leaf) < f.size()) t->focus_frame = f[static_cast<std::size_t>(c.focus_leaf)];
        } else if (c.focused) {
            if (t->split_of) {
                if (Tab* root = find_tab(m, t->split_of)) focus_on(*root, t->id);
            } else if (is_split(*t)) {
                focus_on(*t, t->id);
            }
        }
    }
    // each window: when it was made and left, and its last tab (⌃A l)
    std::size_t k = 0;
    for (const auto& w : h.windows) {
        if (k >= made.size()) break;
        Tab* first = find_tab(m, made[k]);
        if (Window* win = first ? find_window(m, first->window) : nullptr) {
            if (w.created_ms) win->created_ms = w.created_ms;
            win->left_ms = w.left_ms;
            if (w.previous >= 0 && static_cast<std::size_t>(w.previous) < w.tabs.size() && k + static_cast<std::size_t>(w.previous) < made.size())
                if (const Tab* p = find_tab(m, made[k + static_cast<std::size_t>(w.previous)]); p && !p->split_of && p->id != win->active)
                    win->previous = p->id;
        }
        k += w.tabs.size();
    }
    return {std::move(m), std::move(cmd)};
}

namespace {
/// The saved-state file's bytes: the layout (`st`, its screens empty) and
/// each tab's output (`screens`, in the same order), written out as
/// wire::encode would write the Saved frame -- each screen copied once,
/// straight into the file's bytes. Pure: the background writer runs it.
std::string encode_state(const proto::Saved& st, const std::vector<maya::shared<std::string>>& screens, const proto::SavedRecency& rec,
                         const std::vector<maya::shared<std::string>>& packs) {
    std::string out(proto::kSavedMagic, sizeof proto::kSavedMagic);
    const auto fp = wire::to_le(proto::kSavedFingerprint);
    out.append(reinterpret_cast<const char*>(&fp), sizeof fp);
    std::size_t bytes = 64;
    for (const auto& s : screens) bytes += s->size() + 256;
    for (const auto& p : packs) bytes += p->size() + 4;
    out.reserve(out.size() + bytes);
    const std::size_t at = out.size();
    out.append(4, '\0');
    wire::encode(out, st.saved_ms);
    wire::encode(out, static_cast<std::uint32_t>(st.windows.size()));
    std::size_t k = 0;
    for (const auto& sw : st.windows) {
        wire::encode(out, sw.name);
        wire::encode(out, sw.active);
        wire::encode(out, sw.term);
        wire::encode(out, sw.colorterm);
        wire::encode(out, static_cast<std::uint32_t>(sw.tabs.size()));
        for (const auto& stab : sw.tabs) {
            wire::encode(out, stab.pane_of);
            wire::encode(out, stab.layout);
            wire::encode(out, stab.name);
            wire::encode(out, stab.cwd);
            wire::encode(out, stab.command);
            wire::encode(out, stab.size);
            wire::encode(out, k < screens.size() ? *screens[k] : stab.screen);
            ++k;
        }
    }
    const auto len = wire::to_le(static_cast<std::uint32_t>(out.size() - at - 4));
    std::memcpy(out.data() + at, &len, 4);
    // where you left off: a trailer older zeros never read (they stop after the frame)
    out.append(proto::kRecencyMagic, sizeof proto::kRecencyMagic);
    const auto rfp = wire::to_le(proto::kRecencyFingerprint);
    out.append(reinterpret_cast<const char*>(&rfp), sizeof rfp);
    wire::append_frame(out, rec);
    // each tab's cells, packed: read back without parsing (older zeros stop before)
    if (!packs.empty()) {
        out.append(proto::kPacksMagic, sizeof proto::kPacksMagic);
        const auto put32 = [&](std::size_t v) {
            const auto le = wire::to_le(static_cast<std::uint32_t>(v));
            out.append(reinterpret_cast<const char*>(&le), 4);
        };
        put32(packs.size());
        for (const auto& p : packs) {
            put32(p->size());
            out += *p;
        }
    }
    return out;
}

/// The background writer (a jaal task, off the loop): the file's bytes,
/// written atomically; the loop hears when it's down.
void write_state(maya::Sink<Server::Msg> done, std::string path, proto::Saved st, std::vector<maya::shared<std::string>> screens,
                 proto::SavedRecency rec, std::vector<maya::shared<std::string>> packs) {
    (void)sys::write_private(path, encode_state(st, screens, rec, packs));
    done.send(SaveDone{});
}

/// Save the state now -- in the background: what the loop does is collect
/// the layout and hand over each tab's saved output (shared, not copied).
/// One write at a time; if one is under way, the next follows it.
void request_save(Server::Model& m, Fx& fx) {
    if (m.state_path.empty()) return;
    if (m.saving) {
        m.save_again = true;
        return;
    }
    m.saving = true;
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    proto::SavedRecency rec;
    std::vector<maya::shared<std::string>> screens;
    std::vector<maya::shared<std::string>> packs;
    proto::Saved st = saved_state(m, now, nullptr, false, &rec, &screens, &packs);
    fx.cmds.push_back(Cmd::task(&write_state, m.state_path, std::move(st), std::move(screens), std::move(rec), std::move(packs)));
}
}  // namespace

std::string Server::save(const Model& m, std::int64_t now_ms) {
    proto::SavedRecency rec;
    std::vector<maya::shared<std::string>> screens;
    std::vector<maya::shared<std::string>> packs;
    const proto::Saved st = saved_state(m, now_ms, nullptr, false, &rec, &screens, &packs);
    return encode_state(st, screens, rec, packs);
}

std::pair<Server::Model, Server::Cmd> Server::restore(std::string_view bytes, std::int64_t now_ms, bool* unread) {
    Model m;
    if (unread) *unread = !bytes.empty();  // (until it's read: a file with something in it that gives nothing)
    if (bytes.size() < 20 || bytes.substr(0, 8) != std::string_view(proto::kSavedMagic, 8)) return {std::move(m), Cmd::none()};
    std::uint64_t fp = 0;
    std::memcpy(&fp, bytes.data() + 8, 8);
    if (wire::to_le(fp) != proto::kSavedFingerprint) return {std::move(m), Cmd::none()};  // another zero's format
    // Read where it is: a file isn't a message. Every tab's output together
    // can be more than a frame on a socket may carry (wire::kMaxFrame) --
    // many tabs of long coloured lines -- and a save too big to read back
    // would be every window lost.
    std::uint32_t flen = 0;
    std::memcpy(&flen, bytes.data() + 16, 4);
    flen = wire::to_le(flen);
    if (bytes.size() - 20 < flen) return {std::move(m), Cmd::none()};
    proto::Saved saved;
    {
        wire::Reader r{bytes.substr(20, flen)};
        if (auto ok = wire::decode(r, saved); !ok || r.left() != 0) return {std::move(m), Cmd::none()};
    }
    if (unread) *unread = false;
    // the trailer, if there is one of this shape: after the frame
    std::optional<proto::SavedRecency> rec;
    std::uint32_t len = 0;
    std::memcpy(&len, bytes.data() + 16, 4);
    const std::size_t end = 16 + 4 + static_cast<std::size_t>(wire::to_le(len));
    std::vector<std::string> packs;
    if (bytes.size() >= end + 16 && bytes.substr(end, 8) == std::string_view(proto::kRecencyMagic, 8)) {
        std::uint64_t rfp = 0;
        std::memcpy(&rfp, bytes.data() + end + 8, 8);
        if (wire::to_le(rfp) == proto::kRecencyFingerprint) {
            wire::FrameReader<proto::SavedRecency> rr;
            rr.feed(bytes.substr(end + 16));
            if (auto r = rr.next(); r && *r && (*r)->windows.size() == saved.windows.size()) rec = std::move(**r);
            // ...and after it, each tab's pack
            std::uint32_t rlen = 0;
            if (bytes.size() >= end + 20) std::memcpy(&rlen, bytes.data() + end + 16, 4);
            std::size_t at = end + 16 + 4 + static_cast<std::size_t>(wire::to_le(rlen));
            const auto get32 = [&](std::uint32_t& v) {
                if (bytes.size() < at + 4) return false;
                std::memcpy(&v, bytes.data() + at, 4);
                v = wire::to_le(v);
                at += 4;
                return true;
            };
            std::uint32_t n = 0;
            if (bytes.size() >= at + 8 && bytes.substr(at, 8) == std::string_view(proto::kPacksMagic, 8) && (at += 8, get32(n))) {
                for (std::uint32_t k = 0; k < n && k < 100'000; ++k) {
                    std::uint32_t plen = 0;
                    if (!get32(plen) || bytes.size() < at + plen) {
                        packs.clear();  // (cut short: every tab from its screen)
                        break;
                    }
                    packs.emplace_back(bytes.substr(at, plen));
                    at += plen;
                }
            }
        }
    }
    return from_saved(saved, {}, now_ms, rec ? &*rec : nullptr, nullptr, packs.empty() ? nullptr : &packs);
}

std::pair<Server::Model, Server::Cmd> Server::from_saved(const proto::Saved& st, const std::vector<Adopted>& adopted, std::int64_t now_ms,
                                                         const proto::SavedRecency* recent, std::vector<TabId>* made_out,
                                                         std::vector<std::string>* packs) {
    Model m;
    Fx fx;
    m.defer_spawns = true;  // (each new shell waits in spawn_later; the end starts the right ones)
    std::size_t nth = 0;  // which saved tab, counting across windows (adopted[nth])
    std::vector<std::pair<WindowId, const proto::SavedRecent*>> recency;
    std::vector<std::vector<TabId>> all_made;  // per saved window with tabs: its buffers, by place in its list
    for (std::size_t wk = 0; wk < st.windows.size(); ++wk) {
        const auto& sw = st.windows[wk];
        if (sw.tabs.empty()) continue;
        Window& w = create_window(m, sw.name, sw.tabs.front().cwd, now_ms);
        if (recent && wk < recent->windows.size()) recency.emplace_back(w.id, &recent->windows[wk]);
        Client who;  // the terminal they were started for
        who.term = sw.term;
        std::vector<TabId> order;
        std::vector<TabId> made;  // by place in the saved list
        std::uint32_t active_at = 0;
        for (std::size_t k = 0; k < sw.tabs.size(); ++k) {
            const auto& stab = sw.tabs[k];
            const bool pane = stab.pane_of >= 0 && stab.pane_of < static_cast<std::int32_t>(made.size());
            const Adopted* live = nth < adopted.size() && adopted[nth].fd >= 0 ? &adopted[nth] : nullptr;
            std::string* packed = packs && nth < packs->size() && toe::term::is_packed((*packs)[nth]) ? &(*packs)[nth] : nullptr;
            ++nth;
            Tab& t = create_tab(m, w, stab.size, stab.cwd, stab.command, who, now_ms, fx, !pane, live);
            t.name = stab.name;
            if (pane) {
                t.split_of = made[static_cast<std::size_t>(stab.pane_of)];
                if (Tab* home = find_tab(m, t.split_of)) home->owned.push_back(t.id);
            }
            // its saved output, put back on first use (Tab::term()): the
            // server answers before a byte of it is read; the rest go back
            // in the background (FeedSlice). Packed: toe's own cells, no
            // parsing -- a new shell under them keeps none of the old one's
            // modes. One buffer, shared with what the next save writes.
            t.saved_screen = maya::shared<std::string>::make(stab.screen);  // (what it saved is what it shows: nothing to paint again)
            if (packed) t.saved_pack = maya::shared<std::string>::make(std::move(*packed));
            t.unfed = Tab::Unfed{packed ? *t.saved_pack : *t.saved_screen, {}, packed && !live, {}, {}, {}};
            m.unfed.push_back(t.id);
            t.saved_gen = t.out_gen;
            // a new shell: its old output, then a quiet line saying what
            // happened, its prompt under it. Handed over: the same shell, as it was.
            // What ran in it waits at the new prompt, typed but not run: ↵ runs
            // it again, ⌃U drops it (only text: nothing that could press ↵ itself).
            std::string was;
            if (const proto::SavedRecent* r = recent && wk < recent->windows.size() ? &recent->windows[wk] : nullptr; r && k < r->running.size())
                for (const char ch : r->running[k])
                    if (static_cast<unsigned char>(ch) >= 0x20 && ch != 0x7f) was += ch;
            if (!live) {
                t.unfed->after = was.empty() ? "\x1b[2m── zero restarted · a new shell, same folder ──\x1b[0m\r\n"
                                             : "\x1b[2m── zero restarted · a new shell, same folder · it was running " + was +
                                                   ": ↵ runs it again, ⌃U drops it ──\x1b[0m\r\n";
                t.retype = std::move(was);
            }
            made.push_back(t.id);
            if (made_out) made_out->push_back(t.id);
            if (!pane) {
                if (k <= sw.active) active_at = static_cast<std::uint32_t>(order.size());
                order.push_back(t.id);
            }
        }
        all_made.push_back(made);
        w.tabs = order;  // as they were (create_tab inserts after the active tab)
        w.active = order[std::min<std::size_t>(active_at, order.size() - 1)];
        w.previous = {};
    }
    // Each tab's frames, every window there now: "#k" a buffer of its window,
    // "@w.k" one of window w's. A layout that names something it can't
    // show (a damaged file) is dropped: the tab shows its own.
    for (std::size_t wk = 0, wi = 0; wk < st.windows.size(); ++wk) {
        const auto& sw = st.windows[wk];
        if (sw.tabs.empty()) continue;
        const auto& made = all_made[wi];
        for (std::size_t k = 0; k < sw.tabs.size() && k < made.size(); ++k) {
            const std::string& lay = sw.tabs[k].layout;
            if (lay.empty() || lay.size() > 4096) continue;  // (a damaged file can't recurse us to death)
            Tab* root = find_tab(m, made[k]);
            if (!root || root->split_of) continue;
            std::size_t pos = 0;
            bool ok = true;
            const auto num = [&] {
                std::size_t v = 0;
                while (pos < lay.size() && lay[pos] >= '0' && lay[pos] <= '9') v = v * 10 + static_cast<std::size_t>(lay[pos++] - '0');
                return v;
            };
            const auto parse = [&](auto&& self) -> int {
                if (pos >= lay.size()) return ok = false, -1;
                const int at = static_cast<int>(root->layout.size());
                root->layout.emplace_back();
                if (lay[pos] == '#' || lay[pos] == '@') {
                    std::size_t win = wi;
                    if (lay[pos++] == '@') {
                        win = num();
                        if (pos >= lay.size() || lay[pos++] != '.') return ok = false, -1;
                    }
                    const std::size_t idx = num();
                    if (win >= all_made.size() || idx >= all_made[win].size()) return ok = false, -1;
                    root->layout[static_cast<std::size_t>(at)].buffer = all_made[win][idx];
                    return at;
                }
                if (lay[pos] != '|' && lay[pos] != '-') return ok = false, -1;
                const bool across = lay[pos++] == '|';
                const int pct = static_cast<int>(std::min<std::size_t>(num(), 100));
                if (pos >= lay.size() || lay[pos++] != '(') return ok = false, -1;
                const int a = self(self);
                if (pos >= lay.size() || lay[pos++] != ',') return ok = false, -1;
                const int b = self(self);
                if (pos >= lay.size() || lay[pos++] != ')') return ok = false, -1;
                root->layout[static_cast<std::size_t>(at)] = FrameNode{{}, across, std::clamp(pct, 5, 95), a, b};
                return at;
            };
            parse(parse);
            ok = ok && pos == lay.size();
            std::vector<TabId> leaves = ok ? frames_of(*root) : std::vector<TabId>{};
            ok = ok && !leaves.empty();
            for (const TabId p : leaves) ok = ok && find_tab(m, p);
            if (ok) {
                // A zero from before frames each owned their shell could show one
                // shell in two frames, or another tab's: keep the first frame of
                // each of this tab's own shells, drop the rest.
                std::vector<TabId> seen;
                std::vector<std::uint32_t> drop;
                ensure_frame_ids(*root);
                for (const auto& n : root->layout) {
                    if (!n.buffer) continue;
                    const Tab* b = find_tab(m, n.buffer);
                    const bool own = b && (b->id == root->id || b->split_of == root->id);
                    if (!own || std::ranges::find(seen, n.buffer) != seen.end()) drop.push_back(n.frame);
                    else seen.push_back(n.buffer);
                }
                for (const auto f : drop) remove_leaf(root->layout, f);
                ok = !frames_of(*root).empty();
            }
            if (!ok) {
                root->layout.clear();
                continue;
            }
            ensure_frame_ids(*root);
            root->focus_frame = 0;  // (normalize: the first)
            root->area = {};  // laid out when a terminal shows it
            normalize(m, *root);
        }
        ++wi;
    }
    // A frame's shell no frame shows any more (a hidden one, kept running by a
    // zero from before): not ended -- a tab of its own, at the end of its window.
    for (auto& [id, t] : m.tabs) {
        if (!t.split_of) continue;
        Tab* home = find_tab(m, t.split_of);
        if (home && shows_buffer(*home, id)) continue;
        if (home) std::erase(home->owned, id);
        t.split_of = {};
        if (Window* w = find_window(m, t.window)) w->tabs.push_back(id);
    }
    // where you left off: which window was used last, and in which terminals
    for (const auto& [wid, r] : recency)
        if (Window* w = find_window(m, wid)) {
            w->used = r->used;
            w->places = r->places;
        }
    for (const auto& [_, w] : m.windows) m.clock = std::max(m.clock, w.used);
    // the shells: the window used last starts now (a bare `zero` comes back
    // to it), the rest a couple at a time after, most recent first
    m.defer_spawns = false;
    if (!m.spawn_later.empty()) {
        const auto used = [&](TabId id) {
            const Tab* t = find_tab(m, id);
            const Window* w = t ? find_window(m, t->window) : nullptr;
            return w ? w->used : 0;
        };
        std::ranges::stable_sort(m.spawn_later, [&](const auto& a, const auto& b) { return used(a.first) > used(b.first); });
        if (const Tab* first = find_tab(m, m.spawn_later.front().first)) spawn_window(m, first->window, fx);
    }
    m.dirty = false;
    m.layout_dirty = false;
    return {std::move(m), fx.done()};
}

Cmd Server::update(Model& m, HandoffAsked h) {
    if (!m.restarting.empty() || m.handed) return Cmd::none();  // (one at a time)
    // Two steps, so nothing is lost on the way. First every terminal is told
    // (and sends what it still had: keys, a resize), and the shells' output
    // is held in their terminals -- not read, so not half-shown. Then, once
    // each terminal said it's ready, or after a moment, the hand-off.
    std::fprintf(stderr, "zero: handing %zu window(s) over to %s\n", m.windows.size(), h.exe.c_str());
    m.restarting = std::move(h.exe);
    m.restart_deadline = wall_ms() + 1500;
    Fx fx;
    fx.cmds.emplace_back(HoldPtys{true});
    bool any = false;
    for (auto& [_, c] : m.clients) {
        c.restart_ready = !(c.attach_mode && c.hello);
        if (c.restart_ready) continue;
        any = true;
        fx.send(c, restarting(m, c));
    }
    if (!any) return finish_restart(m, fx);
    return fx.done();
}

Cmd Server::update(Model& m, HandoffFailed) {
    // the exec didn't happen: never mind -- everyone carries on with this zero
    std::fprintf(stderr, "zero: the hand-off didn't happen; carrying on\n");
    m.restarting.clear();
    m.handed = false;
    Fx fx;
    fx.cmds.emplace_back(HoldPtys{false});
    for (auto& [_, c] : m.clients)
        if (c.attach_mode && c.hello) {
            fx.send(c, proto::Restarting{});
            fx.notice(c, proto::Level::error, "", "couldn't restart · nothing changed");
        }
    return fx.done();
}

Cmd Server::update(Model& m, SaveTick) {
    ++m.save_ticks;
    if (!m.layout_dirty && !(m.screen_dirty && m.save_ticks >= kScreenEvery)) return Cmd::none();
    m.layout_dirty = m.screen_dirty = false;
    m.save_ticks = 0;
    Fx fx;
    request_save(m, fx);
    return fx.done();
}

/// A slice of painting tabs' saved output: a few lines at a time (each
/// history line is painted once, as it scrolls in), tab after tab, for
/// about kSavePaintUs -- then the loop is free again. A key waits for a
/// slice at most, never for a tab's history, let alone every tab's.
Cmd Server::update(Model& m, SaveSlice) {
    const int lines = saved_lines_for(m.tabs.size());
    const auto t0 = std::chrono::steady_clock::now();
    for (std::size_t n = m.stale.size(); n > 0 && !m.stale.empty(); --n) {
        Tab* t = find_tab(m, m.stale.front());
        m.stale.pop_front();
        if (!t) continue;
        const toe::term::Model& tm = *t->term();
        // the whole history (what a hand-off takes) -- newest first, so what
        // a save writes (the newest `lines`) is there long before the rest
        const bool all = t->transcript.update(tm, static_cast<int>(tm.screen.max_history()), 48);
        const auto hist = static_cast<std::size_t>(tm.screen.viewport_to_abs(0));
        const bool enough = tm.screen.on_alt_screen() || t->transcript.lines.size() >= std::min(hist, static_cast<std::size_t>(lines));
        if (all) t->save_queued = false;
        else m.stale.push_back(t->id);  // (more to pack: its turn comes round again)
        if (enough && t->saved_gen != t->out_gen) {
            if (tm.screen.on_alt_screen()) {  // a full-screen program: what it shows, as lines (a new shell goes under them)
                t->saved_screen = maya::shared<std::string>::make(term::transcript(tm, lines));
                t->saved_pack.reset();
            } else {  // toe's own cells, packed row by row as they scrolled in -- and the screen as text, for an older zero
                t->saved_pack = maya::shared<std::string>::make(t->transcript.pack(tm, lines));
                t->saved_screen = maya::shared<std::string>::make(term::transcript(tm, tm.screen.size().rows));
            }
            t->saved_gen = t->out_gen;
        }
        if (std::chrono::steady_clock::now() - t0 > std::chrono::microseconds(kSavePaintUs)) break;
    }
    return Cmd::none();
}

Cmd Server::update(Model& m, SaveDone) {
    m.saving = false;
    if (m.save_again) {  // it changed while that one was written: the newest goes down too
        m.save_again = false;
        Fx fx;
        request_save(m, fx);
        return fx.done();
    }
    if (m.quit_after) return Cmd::quit(0);  // (the last save is down: the end)
    return Cmd::none();
}

/// What a tab runs is noticed when it prints; a quiet command (sleep, cat,
/// a REPL waiting, a build that hasn't said anything yet) would keep the
/// folder's name. So the host looks again every 600 ms: an ioctl a tab.
///
/// A tab that said a zero runs in it (its keys go there) is believed while
/// something could be: once its own shell has had the terminal back for a
/// moment, nothing is -- the connection dropped before the goodbye, or it
/// was only a file that said so.
Cmd Server::update(Model& m, FgTick) {
    const std::int64_t now = wall_ms();
    for (auto& [_, t] : m.tabs) {
        if (!t.nested || now - t.nested_ms < 2000) continue;
        const Tab* by = find_tab(m, t.nested_by);
        if (by && (by->program.empty() || !is_shell(by->program))) continue;
        t.nested = false;
        m.dirty = true;
    }
    return SampleFg{};
}

/// After a restart: a few tabs' saved screens back (Tab::term() does it),
/// most recently used windows first, ~2 ms a slice -- whatever a terminal
/// asks for meanwhile is put back the moment it's asked for.
Cmd Server::update(Model& m, FeedSlice) {
    if (m.unfed.size() > 1 && m.unfed_sorted == false) {
        m.unfed_sorted = true;  // (once: the windows used last first)
        std::ranges::stable_sort(m.unfed, [&](TabId a, TabId b) {
            const Tab* x = find_tab(m, a);
            const Tab* y = find_tab(m, b);
            const Window* wx = x ? find_window(m, x->window) : nullptr;
            const Window* wy = y ? find_window(m, y->window) : nullptr;
            return (wx ? wx->used : 0) > (wy ? wy->used : 0);
        });
    }
    const auto t0 = std::chrono::steady_clock::now();
    bool any = false;
    while (!m.unfed.empty()) {
        const Tab* t = find_tab(m, m.unfed.front());
        m.unfed.pop_front();
        if (t && t->unfed) (void)t->term(), any = true;
        if (std::chrono::steady_clock::now() - t0 > std::chrono::microseconds(1000)) break;
    }
    if (any) m.dirty = true;  // (listings said what they could without it: now the rest -- titles, commands)
    return Cmd::none();
}

/// After a crash or a reboot: a couple more of the waiting shells (forking
/// one is a millisecond or two of the loop's time: a few a tick, a key
/// never waits behind thirty).
Cmd Server::update(Model& m, SpawnSlice) {
    Fx fx;
    for (int k = 0; k < 2 && !m.spawn_later.empty(); ++k) {
        auto [id, spec] = std::move(m.spawn_later.front());
        m.spawn_later.pop_front();
        if (const Tab* t = find_tab(m, id)) {
            spec.size = t->size;
            spec.umask = m.umask;  // (a terminal has said hello since: its shell's, not the daemon's)
            dress(m, spec, m.env);
            fx.cmds.emplace_back(Spawn{id, std::move(spec)});
        }
    }
    return fx.done();
}

Server::Sub Server::subscribe(const Model& m) {
    using namespace std::chrono_literals;
    const auto [repaint, push, unsaved, tabs, stale, unfed, spawning] = subs_key(m);
    std::vector<Sub> subs;
    if (spawning) subs.push_back(Sub::every(5ms, SpawnSlice{}));
    if (unfed) subs.push_back(Sub::every(10ms, FeedSlice{}));  // (≤ 1 ms of every 10: a terminal arriving never waits on it)
    if (unsaved) subs.push_back(Sub::every(1000ms, SaveTick{}));
    if (stale) subs.push_back(Sub::every(20ms, SaveSlice{}));
    if (repaint) subs.push_back(Sub::every(33ms, Tick{}));
    if (push) subs.push_back(Sub::every(200ms, Push{}));
    if (tabs) subs.push_back(Sub::every(600ms, FgTick{}));
    if (subs.empty()) return Sub::none();
    if (subs.size() == 1) return std::move(subs.front());
    return Sub::batch(std::move(subs));
}

}  // namespace zero::server
