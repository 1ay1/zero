// zero's UI canvas: cells plus a hit map, placed at any terminal row. The
// views themselves are laid out with maya (view.cpp) and rasterized here.

#include "zero/ui/inline.hpp"

#include <algorithm>

#include <toe/term/width.hpp>

namespace zero::ui {

namespace {

// Decode one UTF-8 codepoint; returns bytes consumed (>= 1).
std::size_t decode(std::string_view s, std::size_t i, char32_t& cp) {
    const auto b = static_cast<unsigned char>(s[i]);
    std::size_t n = b < 0x80 ? 1 : (b >> 5) == 6 ? 2 : (b >> 4) == 14 ? 3 : (b >> 3) == 30 ? 4 : 1;
    if (i + n > s.size()) n = 1;
    if (n == 1) {
        cp = b;
        return 1;
    }
    cp = b & (0x7f >> n);
    for (std::size_t k = 1; k < n; ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3f);
    return n;
}

void put_utf8(std::string& out, char32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

int cp_width(char32_t cp) {
    const int w = toe::term::codepoint_width(cp);
    return w <= 0 ? 0 : w;
}

std::uint32_t mix(std::uint32_t a, std::uint32_t b, float t) {
    const auto ch = [&](int sh) {
        const float x = static_cast<float>((a >> sh) & 255), y = static_cast<float>((b >> sh) & 255);
        return static_cast<std::uint32_t>(x + (y - x) * t + 0.5f) << sh;
    };
    return ch(16) | ch(8) | ch(0);
}

}  // namespace

std::vector<Item> panel_items(const proto::Windows& ws, const std::vector<Machine>& machines) {
    std::vector<Item> out;
    for (int w = 0; w < static_cast<int>(ws.list.size()); ++w) {
        out.push_back({w, -1});
        for (int t = 0; t < static_cast<int>(ws.list[static_cast<std::size_t>(w)].tabs.size()); ++t) out.push_back({w, t});
    }
    for (int k = 0; k < static_cast<int>(machines.size()); ++k) {
        out.push_back({-1, -1, k});
        for (int j = 0; j < static_cast<int>(machines[static_cast<std::size_t>(k)].windows.size()); ++j) out.push_back({-1, -1, k, j});
    }
    return out;
}

int text_width(std::string_view s) {
    int w = 0;
    for (std::size_t i = 0; i < s.size();) {
        char32_t cp;
        i += decode(s, i, cp);
        w += cp_width(cp);
    }
    return w;
}

std::string fit_path(std::string_view path, int w) {
    if (w <= 0) return {};
    if (text_width(path) <= w) return std::string(path);
    // its folders: the first ("~", or "" for /) and the last stay whole
    std::vector<std::string> parts;
    for (std::size_t i = 0;;) {
        const auto j = path.find('/', i);
        parts.emplace_back(path.substr(i, j == path.npos ? path.npos : j - i));
        if (j == path.npos) break;
        i = j + 1;
    }
    const auto join = [&](std::size_t from) {
        std::string out = parts[0];
        if (from > 1) out += "/…";
        for (std::size_t k = from; k < parts.size(); ++k) out += "/" + parts[k];
        return out;
    };
    if (parts.size() > 2) {
        // Candidates: the first few folders between dropped ("~/…/zero"), the
        // next few cut to a letter (two for .dotdirs: "~/.c/hypr"); the one
        // that says the most -- the widest that fits -- wins.
        const auto full = parts;
        const auto initial = [](const std::string& p) {
            const int keep = p.starts_with('.') ? 2 : 1;
            std::size_t n = 0;
            for (int got = 0; n < p.size() && got < keep; ++got) {
                char32_t cp;
                n += decode(p, n, cp);
            }
            return p.substr(0, n);
        };
        const std::size_t mid = parts.size() - 2;  // folders between the first and the last
        std::string best;
        int best_w = -1;
        for (std::size_t drop = 0; drop <= mid; ++drop)
            for (std::size_t cut = 0; cut + drop <= mid; ++cut) {
                parts = full;
                for (std::size_t k = 1 + drop; k < 1 + drop + cut; ++k) parts[k] = initial(parts[k]);
                const std::string s = join(1 + drop);
                if (const int sw = text_width(s); sw <= w && sw > best_w) best = s, best_w = sw;
            }
        if (best_w >= 0) return best;
    }
    // the end of the last folder
    std::vector<std::size_t> starts;
    for (std::size_t i = 0; i < path.size();) {
        starts.push_back(i);
        char32_t cp;
        i += decode(path, i, cp);
    }
    int used = 0;
    std::size_t from = path.size();
    for (auto it = starts.rbegin(); it != starts.rend(); ++it) {
        const int cw = text_width(path.substr(*it, from - *it));
        if (used + cw > w - 1) break;
        used += cw;
        from = *it;
    }
    return "…" + std::string(path.substr(from));
}

Canvas::Canvas(int w, int h, Style fill)
    : w_{std::max(w, 0)}, h_{std::max(h, 0)},
      cells_(static_cast<std::size_t>(w_ * h_), Cell{U' ', 1, fill}),
      hits_(static_cast<std::size_t>(w_ * h_)) {}

int Canvas::text(int x, int y, std::string_view s, Style st, Target t, int max_x) {
    if (y < 0 || y >= h_) return x;
    if (max_x < 0 || max_x > w_) max_x = w_;
    for (std::size_t i = 0; i < s.size();) {
        char32_t cp;
        i += decode(s, i, cp);
        const int cw = cp_width(cp);
        if (cw == 0) continue;
        if (x + cw > max_x) break;
        if (x >= 0) {
            put(x, y, cp, cw, st);
            hits_[static_cast<std::size_t>(y * w_ + x)] = t;
            if (cw == 2) hits_[static_cast<std::size_t>(y * w_ + x + 1)] = t;
        }
        x += cw;
    }
    return x;
}

void Canvas::put(int x, int y, char32_t cp, int width, Style st) {
    if (x < 0 || y < 0 || y >= h_ || x + std::max(width, 1) > w_) return;
    const auto at = [&](int cx) -> Cell& { return cells_[static_cast<std::size_t>(y * w_ + cx)]; };
    // Writing over half of a wide glyph orphans its other half: blank it --
    // for every cell this write covers (x, and x+1 when it's wide).
    const int last = x + (width == 2 ? 1 : 0);
    for (int cx = x; cx <= last; ++cx) {
        if (at(cx).width == 0 && cx > 0 && cx == x) at(cx - 1) = {U' ', 1, at(cx - 1).st};
        if (at(cx).width == 2 && cx == last && cx + 1 < w_) at(cx + 1) = {U' ', 1, at(cx + 1).st};
    }
    at(x) = {cp, static_cast<std::uint8_t>(width == 2 ? 2 : 1), st};
    if (width == 2) at(x + 1) = {U' ', 0, st};
}

void Canvas::fill(int x, int y, int w, Style st, Target t) {
    if (y < 0 || y >= h_) return;
    for (int i = std::max(x, 0); i < std::min(x + w, w_); ++i) {
        cells_[static_cast<std::size_t>(y * w_ + i)] = {U' ', 1, st};
        hits_[static_cast<std::size_t>(y * w_ + i)] = t;
    }
}

void Canvas::tint_fg(int x, int y, int w, std::uint32_t from, std::uint32_t to) {
    if (y < 0 || y >= h_) return;
    for (int i = std::max(x, 0); i < std::min(x + w, w_); ++i)
        cells_[static_cast<std::size_t>(y * w_ + i)].st.fg = mix(from, to, w > 1 ? static_cast<float>(i - x) / static_cast<float>(w - 1) : 0.f);
}

void Canvas::tint_bg(int x, int y, int w, std::uint32_t from, std::uint32_t to) {
    if (y < 0 || y >= h_) return;
    for (int i = std::max(x, 0); i < std::min(x + w, w_); ++i)
        cells_[static_cast<std::size_t>(y * w_ + i)].st.bg = mix(from, to, w > 1 ? static_cast<float>(i - x) / static_cast<float>(w - 1) : 0.f);
}

void Canvas::fade(int x, int y, int w, int h, std::uint32_t into, bool left, bool right, bool top, bool bottom) {
    constexpr float amt[3] = {0.7f, 0.45f, 0.2f};  // outermost first
    const auto blend_cell = [&](int cx, int cy, float t) {
        if (cx < 0 || cy < 0 || cx >= w_ || cy >= h_) return;
        auto& st = cells_[static_cast<std::size_t>(cy * w_ + cx)].st;
        st.fg = mix(st.fg, into, t);
        st.bg = mix(st.bg, into, t);
    };
    for (int k = 0; k < 3; ++k) {
        for (int r = y; r < y + h; ++r) {
            if (left && k < w) blend_cell(x + k, r, amt[k]);
            if (right && k < w) blend_cell(x + w - 1 - k, r, amt[k]);
        }
        for (int c = x; c < x + w; ++c) {
            if (top && k < h) blend_cell(c, y + k, amt[k] * 0.8f);
            if (bottom && k < h) blend_cell(c, y + h - 1 - k, amt[k] * 0.8f);
        }
    }
}

void Canvas::invert(int x, int y) {
    if (x < 0 || y < 0 || x >= w_ || y >= h_) return;
    auto& st = cells_[static_cast<std::size_t>(y * w_ + x)].st;
    std::swap(st.fg, st.bg);
    if (st.fg == proto::kDefaultColor) st.fg = 0x1e1e2e;  // (the defaults, reversed: something visible)
    if (st.bg == proto::kDefaultColor) st.bg = 0xcdd6f4;
}

void Canvas::underline(int x, int y) {
    if (x < 0 || y < 0 || x >= w_ || y >= h_) return;
    cells_[static_cast<std::size_t>(y * w_ + x)].st.underline = true;
}

void Canvas::recolor(int x, int y, std::uint32_t fg, std::uint32_t bg) {
    if (x < 0 || y < 0 || x >= w_ || y >= h_) return;
    auto& st = cells_[static_cast<std::size_t>(y * w_ + x)].st;
    st.fg = fg;
    st.bg = bg;
}

void Canvas::blit(const Canvas& src, int x, int y) {
    for (int r = 0; r < src.h_; ++r) {
        const int ty = y + r;
        if (ty < 0 || ty >= h_) continue;
        for (int c = 0; c < src.w_; ++c) {
            const int tx = x + c;
            if (tx < 0 || tx >= w_) continue;
            auto& dst = cells_[static_cast<std::size_t>(ty * w_ + tx)];
            // landing on half of a wide glyph: blank its other half
            if (c == 0 && dst.width == 0 && tx > 0) cells_[static_cast<std::size_t>(ty * w_ + tx - 1)].cp = U' ',
                                                    cells_[static_cast<std::size_t>(ty * w_ + tx - 1)].width = 1;
            dst = src.cells_[static_cast<std::size_t>(r * src.w_ + c)];
            hits_[static_cast<std::size_t>(ty * w_ + tx)] = src.hits_[static_cast<std::size_t>(r * src.w_ + c)];
        }
        const int after = x + src.w_;  // a wide glyph cut by the right edge
        if (after < w_ && after >= 0 && cells_[static_cast<std::size_t>(ty * w_ + after)].width == 0)
            cells_[static_cast<std::size_t>(ty * w_ + after)] = {U' ', 1, cells_[static_cast<std::size_t>(ty * w_ + after)].st};
    }
}

void Canvas::shade(int x, int y, int w, int h, std::uint32_t into, float t) {
    for (int r = std::max(y, 0); r < std::min(y + h, h_); ++r)
        for (int c = std::max(x, 0); c < std::min(x + w, w_); ++c) {
            auto& st = cells_[static_cast<std::size_t>(r * w_ + c)].st;
            const std::uint32_t fg = st.fg == proto::kDefaultColor ? 0xcdd6f4 : st.fg;  // the terminal's defaults, as Mocha
            const std::uint32_t bg = st.bg == proto::kDefaultColor ? 0x1e1e2e : st.bg;
            st.fg = mix(fg, into, t);
            st.bg = mix(bg, into, t);
        }
}

char32_t Canvas::cp_at(int x, int y) const {
    if (x < 0 || y < 0 || x >= w_ || y >= h_) return 0;
    return cells_[static_cast<std::size_t>(y * w_ + x)].cp;
}

void Canvas::hit_rect(int x, int y, int w, int h, Target t) {
    for (int r = std::max(y, 0); r < std::min(y + h, h_); ++r)
        for (int i = std::max(x, 0); i < std::min(x + w, w_); ++i) hits_[static_cast<std::size_t>(r * w_ + i)] = t;
}

Target Canvas::hit(int x, int y) const {
    if (x < 0 || y < 0 || x >= w_ || y >= h_) return {};
    return hits_[static_cast<std::size_t>(y * w_ + x)];
}

std::string Canvas::render(int row0) const { return render_rows(row0, std::vector<bool>(static_cast<std::size_t>(h_), true)); }

std::string Canvas::render_diff(const Canvas& prev, int row0) const {
    if (prev.w_ != w_ || prev.h_ != h_) return render(row0);
    std::vector<bool> which(static_cast<std::size_t>(h_), false);
    bool any = false;
    for (int y = 0; y < h_; ++y)
        for (int x = 0; x < w_ && !which[static_cast<std::size_t>(y)]; ++x)
            if (!(cells_[static_cast<std::size_t>(y * w_ + x)] == prev.cells_[static_cast<std::size_t>(y * w_ + x)]))
                which[static_cast<std::size_t>(y)] = any = true;
    return any ? render_rows(row0, which) : std::string{};
}

std::string Canvas::render_rows(int row0, const std::vector<bool>& which) const {
    std::string out;
    out.reserve(static_cast<std::size_t>(w_ * h_) * 6);
    const auto sgr = [&](const Style& s) {
        out += "\x1b[0";
        if (s.bold) out += ";1";
        if (s.dim) out += ";2";
        if (s.italic) out += ";3";
        if (s.underline) out += ";4";
        // proto::kDefaultColor: the terminal's own default (SGR 39 / 49)
        if (s.fg == proto::kDefaultColor) out += ";39";
        else out += ";38;2;" + std::to_string(s.fg >> 16) + ";" + std::to_string((s.fg >> 8) & 255) + ";" + std::to_string(s.fg & 255);
        if (s.bg == proto::kDefaultColor) out += ";49m";
        else out += ";48;2;" + std::to_string(s.bg >> 16) + ";" + std::to_string((s.bg >> 8) & 255) + ";" + std::to_string(s.bg & 255) + "m";
    };
    for (int y = 0; y < h_; ++y) {
        if (!which[static_cast<std::size_t>(y)]) continue;
        out += "\x1b[" + std::to_string(row0 + y + 1) + ";1H";
        const Style* cur = nullptr;
        for (int x = 0; x < w_; ++x) {
            const auto& cell = cells_[static_cast<std::size_t>(y * w_ + x)];
            // the right half of a wide glyph: printed with it -- unless its
            // left half is gone, then a space (a row never comes out short)
            if (cell.width == 0 && x > 0 && cells_[static_cast<std::size_t>(y * w_ + x - 1)].width == 2) continue;
            if (cell.width == 0) {
                if (!cur || !(*cur == cell.st)) {
                    sgr(cell.st);
                    cur = &cell.st;
                }
                out += ' ';
                continue;
            }
            if (!cur || !(*cur == cell.st)) {
                sgr(cell.st);
                cur = &cell.st;
            }
            put_utf8(out, cell.cp);
        }
    }
    out += "\x1b[0m";
    return out;
}

}  // namespace zero::ui
