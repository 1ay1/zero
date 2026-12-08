// The hand-off format: see zero/server/handoff.hpp. FROZEN -- read it there.

#include "zero/server/handoff.hpp"

#include <charconv>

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
    for (const Window& w : s.windows) {
        put(o, "window", w.name);
        put(o, "term", w.term);
        put(o, "colorterm", w.colorterm);
        put(o, "active", w.active);
        if (w.recent.used) put(o, "used", static_cast<long long>(w.recent.used));
        for (const auto& p : w.recent.places) put(o, "place", p);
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
        }
    }
    put(o, "end", "");
    return o;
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
        if (in.size() < nl + 1 + len + 1 || in[nl + 1 + len] != '\n') return std::nullopt;
        const std::string_view v = in.substr(nl + 1, len);
        in.remove_prefix(nl + 1 + len + 1);

        if (key == "end") return s;
        if (key == "listen") num(v, s.listen_fd);
        else if (key == "lock") num(v, s.lock_fd);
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
        }
        // (anything else: a newer zero's; skipped)
    }
    return std::nullopt;  // no `end`: cut short
}

}  // namespace zero::handoff
