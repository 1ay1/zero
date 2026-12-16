// The hand-off format: see zero/server/handoff.hpp. FROZEN -- read it there.

#include "zero/server/handoff.hpp"

#include <algorithm>
#include <charconv>
#include <vector>

namespace zero::handoff {

namespace {

void put(std::string& o, std::string_view key, std::string_view v) {
    o += key;
    o += ' ';
    o += std::to_string(v.size());
    o += '\n';
    o += v;
    o += '\n';
}
void put(std::string& o, std::string_view key, long long v) { put(o, key, std::to_string(v)); }

template <class T>
void num(std::string_view v, T& out) {
    T x{};
    if (std::from_chars(v.data(), v.data() + v.size(), x).ec == std::errc{}) out = x;
}

}  // namespace

std::string encode(const State& s) {
    std::string o(kHeader);
    put(o, "listen", s.listen_fd);
    put(o, "lock", s.lock_fd);
    if (s.resuming > 0) put(o, "resuming", s.resuming);
    for (const Window& w : s.windows) {
        put(o, "window", w.name);
        put(o, "term", w.term);
        put(o, "colorterm", w.colorterm);
        put(o, "active", w.active);
        if (w.recent.used) put(o, "used", static_cast<long long>(w.recent.used));
        for (const auto& p : w.recent.places) put(o, "place", p);
        if (w.previous >= 0) put(o, "previous", w.previous);
        if (w.created_ms) put(o, "created", static_cast<long long>(w.created_ms));
        if (w.left_ms) put(o, "left", static_cast<long long>(w.left_ms));
        if (w.awaited > 0) put(o, "awaited", w.awaited);
        for (const Tab& t : w.tabs) {
            put(o, "tab", "");
            put(o, "pane_of", t.saved.pane_of);
            put(o, "layout", t.saved.layout);
            put(o, "name", t.saved.name);
            put(o, "cwd", t.saved.cwd);
            for (const auto& a : t.saved.command) put(o, "arg", a);
            put(o, "cols", t.saved.size.cols);
            put(o, "rows", t.saved.size.rows);
            put(o, "pid", t.pid);
            put(o, "fd", t.fd);
            put(o, "screen", t.saved.screen);
            const auto opt = [&](std::string_view k, long long v) { if (v) put(o, k, v); };
            const auto opt_s = [&](std::string_view k, const std::string& v) { if (!v.empty()) put(o, k, v); };
            opt_s("blocks", t.blocks);
            opt("zone", t.zone);
            opt_s("osc7", t.osc7);
            opt_s("program", t.program);
            opt_s("pending", t.pending);
            opt("created", t.created_ms);
            opt("active", t.active_ms);
            opt("unseen", t.unseen_ms);
            opt("left", t.left_ms);
            opt("bell", t.bell);
            opt("done", t.done);
            opt("focused", t.focused);
            opt("zoom", t.zoom);
            opt("seen", static_cast<long long>(t.seen_command));
            if (t.focus_leaf >= 0) put(o, "focus", t.focus_leaf);
            opt("area_cols", t.area.cols);
            opt("area_rows", t.area.rows);
            if (!t.packed.empty()) put(o, "packed", t.packed);
        }
    }
    put(o, "end", "");
    return o;
}

/// Descriptors a hand-off names are this process's own, inherited across the
/// exec: -1 (none) or a real one past stdin/stdout/stderr, and never the same
/// twice -- else a damaged or hostile file would have zero close its own
/// terminal, or adopt one descriptor as two shells.
static bool fds_sane(const State& s) {
    std::vector<int> seen;
    const auto ok = [&](int fd) {
        if (fd == -1) return true;
        if (fd < 3 || std::ranges::find(seen, fd) != seen.end()) return false;
        seen.push_back(fd);
        return true;
    };
    if (!ok(s.listen_fd) || !ok(s.lock_fd)) return false;
    for (const auto& w : s.windows)
        for (const auto& t : w.tabs)
            if (!ok(t.fd)) return false;
    return true;
}

std::optional<State> decode(std::string_view in) {
    if (!in.starts_with(kHeader)) return std::nullopt;
    in.remove_prefix(kHeader.size());
    State s;
    Window* w = nullptr;
    Tab* t = nullptr;
    while (!in.empty()) {
        const auto sp = in.find(' ');
        const auto nl = in.find('\n');
        if (sp == in.npos || nl == in.npos || sp > nl) return std::nullopt;
        const std::string_view key = in.substr(0, sp);
        std::size_t len = 0;
        if (std::from_chars(in.data() + sp + 1, in.data() + nl, len).ec != std::errc{}) return std::nullopt;
        const std::size_t after = in.size() - nl - 1;  // (bytes past the header line: len is checked against it, never added to it)
        if (len > after || after - len < 1 || in[nl + 1 + len] != '\n') return std::nullopt;
        const std::string_view v = in.substr(nl + 1, len);
        in.remove_prefix(nl + 1 + len + 1);

        if (key == "end") return fds_sane(s) ? std::optional<State>{std::move(s)} : std::nullopt;
        if (key == "listen") num(v, s.listen_fd);
        else if (key == "lock") num(v, s.lock_fd);
        else if (key == "resuming") num(v, s.resuming);
        else if (key == "window") {
            w = &s.windows.emplace_back();
            w->name = v;
            t = nullptr;
        } else if (key == "tab") {
            if (!w) return std::nullopt;
            t = &w->tabs.emplace_back();
        } else if (w && !t) {
            if (key == "term") w->term = v;
            else if (key == "colorterm") w->colorterm = v;
            else if (key == "active") num(v, w->active);
            else if (key == "used") num(v, w->recent.used);
            else if (key == "place") w->recent.places.emplace_back(v);
            else if (key == "previous") num(v, w->previous);
            else if (key == "created") num(v, w->created_ms);
            else if (key == "left") num(v, w->left_ms);
            else if (key == "awaited") num(v, w->awaited);
        } else if (t) {
            auto& sv = t->saved;
            if (key == "pane_of") num(v, sv.pane_of);
            else if (key == "layout") sv.layout = v;
            else if (key == "name") sv.name = v;
            else if (key == "cwd") sv.cwd = v;
            else if (key == "arg") sv.command.emplace_back(v);
            else if (key == "cols") num(v, sv.size.cols);
            else if (key == "rows") num(v, sv.size.rows);
            else if (key == "pid") num(v, t->pid);
            else if (key == "fd") num(v, t->fd);
            else if (key == "screen") sv.screen = v;
            else if (key == "blocks") t->blocks = v;
            else if (key == "zone") num(v, t->zone);
            else if (key == "osc7") t->osc7 = v;
            else if (key == "program") t->program = v;
            else if (key == "pending") t->pending = v;
            else if (key == "created") num(v, t->created_ms);
            else if (key == "active") num(v, t->active_ms);
            else if (key == "unseen") num(v, t->unseen_ms);
            else if (key == "left") num(v, t->left_ms);
            else if (key == "bell") num(v, t->bell);
            else if (key == "done") num(v, t->done);
            else if (key == "focused") num(v, t->focused);
            else if (key == "zoom") num(v, t->zoom);
            else if (key == "seen") num(v, t->seen_command);
            else if (key == "focus") num(v, t->focus_leaf);
            else if (key == "area_cols") num(v, t->area.cols);
            else if (key == "area_rows") num(v, t->area.rows);
            else if (key == "packed") t->packed = v;
        }
        // (anything else: a newer zero's; skipped)
    }
    return std::nullopt;  // no `end`: cut short
}

}  // namespace zero::handoff
