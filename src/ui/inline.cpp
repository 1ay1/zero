// zero's UI canvas: cells plus a hit map, placed at any terminal row. The
// views themselves are laid out with maya (view.cpp) and rasterized here.

#include "zero/ui/inline.hpp"
#include "zero/ui/theme.hpp"

#include <algorithm>
#include <charconv>
#include <span>
#include <utility>
#include <vector>

#include <maya/render/placed.hpp>  // the bytes: maya draws zero's cells
#include <maya/style/quantize.hpp>  // 24-bit to the 256-colour palette, perceptually
#include "zero/core/glyph.hpp"
#include <toe/term/grapheme.hpp>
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

/// The halves of a flag (regional indicators) and the skin tones. Whether a
/// terminal draws "🇩🇪" as one glyph of two cells or as two of two, and "👍🏽" as
/// one or two, is up to its grapheme clustering -- and a row drawn here must
/// not drift either way. So a half is drawn as its letter (a flag reads "DE":
/// what a terminal that can't draw it shows), and a tone is left out.
constexpr bool flag_half(char32_t cp) noexcept { return cp >= 0x1F1E6 && cp <= 0x1F1FF; }
constexpr bool skin_tone(char32_t cp) noexcept { return cp >= 0x1F3FB && cp <= 0x1F3FF; }

int cp_width(char32_t cp) {
    if (flag_half(cp)) return 1;
    if (skin_tone(cp)) return 0;
    const int w = toe::term::codepoint_width(cp);
    return w <= 0 ? 0 : w;
}

/// A zero-width code point that is drawn ON the glyph before it and changes
/// nothing about the cells it takes, on every terminal: an accent, a Hebrew
/// point, a nonspacing vowel sign. (Not a joiner or a variation selector: a
/// terminal that clusters them draws fewer cells than one that doesn't, and
/// the row would drift.)
bool draws_on_base(char32_t cp) {
    namespace g = toe::term::grapheme;
    return cp != 0xFE0E && cp != 0xFE0F && !skin_tone(cp) && g::props(cp).gb == g::Gb::Extend;
}

/// Marks are kept as text in a table shared by every canvas (a cell holds an
/// index: it stays a small value that copies and compares). A name has a
/// handful of accents; the table is capped, past it the mark is dropped.
std::vector<std::string>& tails() {
    static std::vector<std::string> t{std::string{}};
    return t;
}

std::uint16_t intern_tail(std::uint16_t was, char32_t cp) {
    auto& t = tails();
    std::string s = t[was];
    if (s.size() > 32) return was;  // (a stack of marks long enough to be noise)
    if (cp < 0x80) s += static_cast<char>(cp);
    else if (cp < 0x800) s += {static_cast<char>(0xC0 | (cp >> 6)), static_cast<char>(0x80 | (cp & 0x3F))};
    else if (cp < 0x10000) s += {static_cast<char>(0xE0 | (cp >> 12)), static_cast<char>(0x80 | ((cp >> 6) & 0x3F)), static_cast<char>(0x80 | (cp & 0x3F))};
    else s += {static_cast<char>(0xF0 | (cp >> 18)), static_cast<char>(0x80 | ((cp >> 12) & 0x3F)), static_cast<char>(0x80 | ((cp >> 6) & 0x3F)), static_cast<char>(0x80 | (cp & 0x3F))};
    for (std::size_t k = 1; k < t.size(); ++k)
        if (t[k] == s) return static_cast<std::uint16_t>(k);
    if (t.size() >= 4096) return was;
    t.push_back(std::move(s));
    return static_cast<std::uint16_t>(t.size() - 1);
}

}  // namespace

std::vector<Item> panel_items(const proto::Windows& ws, std::uint32_t only_window) {
    std::vector<Item> out;
    for (int w = 0; w < static_cast<int>(ws.list.size()); ++w) {
        const auto& win = ws.list[static_cast<std::size_t>(w)];
        if (only_window && win.id != only_window) continue;
        out.push_back({w, -1});
        for (int t = 0; t < static_cast<int>(win.tabs.size()); ++t) {
            out.push_back({w, t});
            const auto& fr = win.tabs[static_cast<std::size_t>(t)].frames;
            if (fr.size() > 1)
                for (int f = 0; f < static_cast<int>(fr.size()); ++f) out.push_back({w, t, f});
        }
    }
    return out;
}

int text_width(std::string_view s) {
    int w = 0;
    if (glyph::clusters()) {
        for (std::size_t i = 0; i < s.size();) {
            const glyph::Glyph g = glyph::next(s, i);
            i += g.len;
            w += g.width;
        }
        return w;
    }
    for (std::size_t i = 0; i < s.size();) {
        char32_t cp;
        i += decode(s, i, cp);
        w += cp_width(cp);
    }
    return w;
}

Unit next_unit(std::string_view s, std::size_t i) {
    if (glyph::clusters()) {
        const glyph::Glyph g = glyph::next(s, i);
        return {g.len, g.width};
    }
    char32_t cp;
    const std::size_t n = decode(s, i, cp);
    return {n, cp_width(cp)};
}

namespace {
// Wide clusters, for the layout: each is a code point of plane 3, whose
// unassigned code points are two cells wide (East Asian Width W) and never drawn.
constexpr char32_t kStandIn = 0x3F000;
constexpr std::size_t kStandIns = 1024;
std::vector<std::string>& stand_ins() {
    static std::vector<std::string> t;
    return t;
}
}  // namespace

bool cluster_of(char32_t stand_in, char32_t& base, std::string_view& marks) {
    if (stand_in < kStandIn || stand_in >= kStandIn + kStandIns) return false;
    const auto& t = stand_ins();
    const std::size_t k = stand_in - kStandIn;
    if (k >= t.size()) return false;
    const std::string_view s = t[k];
    const std::size_t n = decode(s, 0, base);
    marks = s.substr(n);
    return true;
}

std::string for_layout(std::string_view s) {
    // (the UI's own text -- ASCII, accents, box drawing and shapes -- has nothing to join or be a flag)
    bool plain = true;
    for (std::size_t i = 0; i < s.size() && plain; ++i) {
        const auto b = static_cast<unsigned char>(s[i]);
        if (b < 0xE1) continue;
        if (b == 0xE2 && i + 2 < s.size() && static_cast<unsigned char>(s[i + 1]) >= 0x94 && static_cast<unsigned char>(s[i + 1]) <= 0x97) {
            i += 2;
            continue;
        }
        plain = false;
    }
    if (plain) return std::string(s);
    std::string out;
    out.reserve(s.size());
    if (!glyph::clusters()) {
        for (std::size_t i = 0; i < s.size();) {
            char32_t cp;
            const std::size_t n = decode(s, i, cp);
            if (flag_half(cp)) {
                out += static_cast<char>('A' + (cp - 0x1F1E6));
            } else if (!skin_tone(cp)) {
                out.append(s.substr(i, n));
            }
            i += n;
        }
        return out;
    }
    for (std::size_t i = 0; i < s.size();) {
        const glyph::Glyph g = glyph::next(s, i);
        const std::string_view whole = s.substr(i, g.len);
        i += g.len;
        // marks that draw ON a letter, on every terminal, are the layout's own business
        bool joined = false;
        for (std::size_t k = 0; k < g.marks.size();) {
            char32_t cp;
            k += decode(g.marks, k, cp);
            joined = joined || !draws_on_base(cp);
        }
        const auto base_and_accents = [&] {  // (what a terminal that joins nothing here would draw, and no more cells)
            char32_t b;
            out.append(whole.substr(0, decode(whole, 0, b)));
            for (std::size_t k = 0; k < g.marks.size();) {
                char32_t cp;
                const std::size_t n = decode(g.marks, k, cp);
                if (draws_on_base(cp)) out.append(g.marks.substr(k, n));
                k += n;
            }
        };
        if (!joined) {
            out.append(whole);
        } else if (g.width == 2) {
            auto& t = stand_ins();
            std::size_t k = 0;
            while (k < t.size() && t[k] != whole) ++k;
            if (k == t.size() && k < kStandIns) t.emplace_back(whole);
            if (k < t.size()) {
                const char32_t c = kStandIn + static_cast<char32_t>(k);
                out += {static_cast<char>(0xF0 | (c >> 18)), static_cast<char>(0x80 | ((c >> 12) & 0x3F)), static_cast<char>(0x80 | ((c >> 6) & 0x3F)),
                        static_cast<char>(0x80 | (c & 0x3F))};
            } else {
                base_and_accents();  // (the table is full)
            }
        } else {
            base_and_accents();
        }
    }
    return out;
}

std::string fit_path(std::string_view path, int w) {
    if (w <= 0) return {};
    if (path.size() > 4096) {  // (a path from a program: its end is what's read, and the work below follows its length)
        path.remove_prefix(path.size() - 4096);
        while (!path.empty() && (static_cast<unsigned char>(path.front()) & 0xC0) == 0x80) path.remove_prefix(1);
    }
    if (text_width(path) <= w) return std::string(path);
    // its folders: the first ("~", or "" for /) and the last stay whole
    std::vector<std::string> parts;
    for (std::size_t i = 0;;) {
        const auto j = path.find('/', i);
        parts.emplace_back(path.substr(i, j == path.npos ? path.npos : j - i));
        if (j == path.npos) break;
        i = j + 1;
    }
    if (parts.size() > 40) {  // (a path from a program, not a person: the search below is quadratic in its folders)
        parts.erase(parts.begin() + 1, parts.end() - 38);
        parts.insert(parts.begin() + 1, "…");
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
    int lead = -1;  // the cell the last glyph went in: marks that follow are drawn on it
    if (glyph::clusters()) {  // (a terminal that draws a cluster whole: it takes the cells toe counts for it)
        for (std::size_t i = 0; i < s.size();) {
            const glyph::Glyph g = glyph::next(s, i);
            i += g.len;
            if (g.width == 0) {
                if (lead >= 0) {
                    mark(lead, y, g.cp);
                    mark(lead, y, g.marks);
                }
                continue;
            }
            if (x + g.width > max_x) break;
            lead = -1;
            if (x >= 0) {
                put_glyph(x, y, g.cp, g.width, g.marks, st);
                hits_[static_cast<std::size_t>(y * w_ + x)] = t;
                if (g.width == 2) hits_[static_cast<std::size_t>(y * w_ + x + 1)] = t;
                lead = x;
            }
            x += g.width;
        }
        return x;
    }
    for (std::size_t i = 0; i < s.size();) {
        char32_t cp;
        i += decode(s, i, cp);
        const int cw = cp_width(cp);
        if (cw == 0) {
            if (lead >= 0) mark(lead, y, cp);
            continue;
        }
        if (x + cw > max_x) break;
        lead = -1;
        if (flag_half(cp)) cp = U'A' + (cp - 0x1F1E6);
        if (x >= 0) {
            put(x, y, cp, cw, st);
            hits_[static_cast<std::size_t>(y * w_ + x)] = t;
            if (cw == 2) hits_[static_cast<std::size_t>(y * w_ + x + 1)] = t;
            lead = x;
        }
        x += cw;
    }
    return x;
}

void Canvas::mark(int x, int y, char32_t cp) {
    if (x < 0 || y < 0 || x >= w_ || y >= h_ || !draws_on_base(cp)) return;
    Cell& c = cells_[static_cast<std::size_t>(y * w_ + x)];
    if (c.width == 0) return;  // (the right half of a wide glyph: its left half wears it)
    c.tail = intern_tail(c.tail, cp);
}

void Canvas::mark(int x, int y, std::string_view utf8) {
    for (std::size_t i = 0; i < utf8.size();) {
        char32_t cp;
        i += decode(utf8, i, cp);
        mark(x, y, cp);
    }
}

void Canvas::join(int x, int y, std::string_view utf8) {
    if (x < 0 || y < 0 || x >= w_ || y >= h_) return;
    Cell& c = cells_[static_cast<std::size_t>(y * w_ + x)];
    if (c.width == 0) return;
    for (std::size_t i = 0; i < utf8.size();) {
        char32_t cp;
        i += decode(utf8, i, cp);
        c.tail = intern_tail(c.tail, cp);
    }
}

void Canvas::put_glyph(int x, int y, char32_t cp, int width, std::string_view marks, Style st) {
    if (glyph::clusters() || width != 2 || toe::term::codepoint_width(cp) == 2) {
        put(x, y, cp, width, st);
        if (marks.empty()) return;
        if (glyph::clusters()) join(x, y, marks);
        else mark(x, y, marks);
        return;
    }
    // (a cluster that is two cells wide only as a whole -- a heart and its emoji
    // selector -- on a terminal that draws the parts: its narrow glyph, and a gap)
    put(x, y, cp, 1, st);
    put(x + 1, y, U' ', 1, st);
    mark(x, y, marks);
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
    if (st.fg == proto::kDefaultColor) st.fg = pal().base;  // (the defaults, reversed: something visible)
    if (st.bg == proto::kDefaultColor) st.bg = pal().text;
}

void Canvas::underline(int x, int y) {
    if (x < 0 || y < 0 || x >= w_ || y >= h_) return;
    cells_[static_cast<std::size_t>(y * w_ + x)].st.underline = true;
}

bool Canvas::wide_at(int x, int y) const {
    return x >= 0 && y >= 0 && x < w_ && y < h_ && cells_[static_cast<std::size_t>(y * w_ + x)].width == 2;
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
            if (c == 0 && dst.width == 0 && tx > 0) {
                auto& left = cells_[static_cast<std::size_t>(ty * w_ + tx - 1)];
                left = {U' ', 1, left.st};
            }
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
            const std::uint32_t fg = st.fg == proto::kDefaultColor ? pal().text : st.fg;  // the terminal's defaults, as the theme's
            const std::uint32_t bg = st.bg == proto::kDefaultColor ? pal().base : st.bg;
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

// The bytes are maya's (maya::placed): zero's cells, read where they lie.
namespace {
bool g_colors_256 = false;  // the terminal shows 256 colours, not 24-bit
struct View {
    static maya::placed::Pen pen(const Canvas::Cell& c) {
        const auto col = [](std::uint32_t v) {
            if (v == proto::kDefaultColor) return maya::placed::kDefault;
            if (!g_colors_256) return v;
            return maya::placed::kIndexed |
                   maya::color::nearest_256(static_cast<int>(v >> 16), static_cast<int>((v >> 8) & 255), static_cast<int>(v & 255));
        };
        return {col(c.st.fg), col(c.st.bg), c.st.bold, c.st.dim, c.st.italic, c.st.underline,
                c.st.underline_style, c.st.strike, c.st.overline, col(c.st.underline_color)};
    }
    static char32_t glyph(const Canvas::Cell& c) { return c.cp; }
    static std::string_view tail(const Canvas::Cell& c) { return tails()[c.tail]; }
    static int width(const Canvas::Cell& c) { return c.width; }
};
}  // namespace

void set_colors_256(bool on) noexcept { g_colors_256 = on; }
bool colors_256() noexcept { return g_colors_256; }

bool wants_256(std::string_view term_program, std::string_view colorterm, std::string_view term, bool over_ssh) noexcept {
    // A terminal that says it does 24-bit colour does (macOS 26's Terminal
    // sets COLORTERM=truecolor). Apple's Terminal before that doesn't: it
    // shows 38;2 as the wrong hues, as GNU screen does. Every other terminal
    // zero meets on a Mac or Linux does 24-bit, claim or not.
    if (colorterm == "truecolor" || colorterm == "24bit") return false;
    for (const std::string_view name : {"kitty", "ghostty", "wezterm", "alacritty", "foot", "iterm", "konsole", "contour", "direct"})
        if (term.contains(name)) return false;
    // (over ssh neither variable comes along: one that showed nothing may be
    // Apple's, and the nearest colour is right on any)
    return term_program == "Apple_Terminal" || term.starts_with("screen") || over_ssh;
}

namespace {
/// One SGR's parameters with the 24-bit colours in them made palette ones.
std::string nearest_sgr(std::string_view params) {
    std::vector<std::string_view> f;
    for (std::size_t i = 0;;) {
        const auto e = params.find(';', i);
        f.push_back(params.substr(i, e == params.npos ? e : e - i));
        if (e == params.npos) break;
        i = e + 1;
    }
    std::string out;
    bool any = false;
    const auto put = [&](std::string_view s) {
        if (std::exchange(any, true)) out += ';';
        out += s;
    };
    const auto num = [](std::string_view s) {
        int v = 0;
        std::from_chars(s.data(), s.data() + s.size(), v);
        return std::clamp(v, 0, 255);
    };
    // (an underline's own colour is left out: a terminal without 24-bit
    // rarely has them, and would read 58;5 as blinking)
    const auto colour = [&](std::string_view what, std::string_view r, std::string_view g, std::string_view b) {
        if (what != "58") put(std::string(what) + ";5;" + std::to_string(maya::color::nearest_256(num(r), num(g), num(b))));
    };
    const auto coloured = [](std::string_view s) { return s == "38" || s == "48" || s == "58"; };
    for (std::size_t i = 0; i < f.size(); ++i) {
        if (coloured(f[i]) && i + 1 < f.size()) {
            if (f[i + 1] == "2" && i + 4 < f.size()) {
                colour(f[i], f[i + 2], f[i + 3], f[i + 4]);
                i += 4;
                continue;
            }
            if (f[i + 1] == "5" && i + 2 < f.size()) {  // (its index may be a 38 too)
                put(f[i]), put(f[i + 1]), put(f[i + 2]);
                i += 2;
                continue;
            }
        }
        if (f[i].size() > 5 && coloured(f[i].substr(0, 2)) && f[i].substr(2, 3) == ":2:") {
            std::vector<std::string_view> c;  // r:g:b, or colourspace:r:g:b and what follows
            for (std::string_view rest = f[i].substr(5);;) {
                const auto e = rest.find(':');
                c.push_back(rest.substr(0, e));
                if (e == rest.npos) break;
                rest.remove_prefix(e + 1);
            }
            if (const std::size_t at = c.size() > 3; c.size() >= 3) {
                colour(f[i].substr(0, 2), c[at], c[at + 1], c[at + 2]);
                continue;
            }
        }
        put(f[i]);
    }
    return any ? "\x1b[" + out + "m" : std::string{};  // (nothing left isn't a reset)
}
}  // namespace

std::string nearest_colors(std::string bytes) {
    std::string out;
    std::size_t done = 0;
    for (std::size_t at = bytes.find("\x1b["); at != bytes.npos; at = bytes.find("\x1b[", at + 2)) {
        const std::size_t e = bytes.find_first_not_of("0123456789;:", at + 2);
        if (e == bytes.npos || bytes[e] != 'm') continue;
        const std::string_view params = std::string_view(bytes).substr(at + 2, e - at - 2);
        if (!params.contains("8;2;") && !params.contains("8:2:")) continue;
        out.append(bytes, done, at - done);
        out += nearest_sgr(params);
        done = e + 1;
    }
    if (done == 0) return bytes;
    return out.append(bytes, done, bytes.npos);
}

std::string Canvas::render(int row0) const {
    std::string out;
    maya::placed::emit(out, std::span<const Cell>(cells_), w_, h_, row0, View{});
    return out;
}

std::string Canvas::render_diff(const Canvas& prev, int row0) const {
    if (prev.w_ != w_ || prev.h_ != h_) return render(row0);
    std::string out, row;
    const auto at = [&](const Canvas& c, int x, int y) -> const Cell& { return c.cells_[static_cast<std::size_t>(y * w_ + x)]; };
    for (int y = 0; y < h_; ++y) {
        int a = 0, b = w_;  // the cells [a, b) that differ
        while (a < w_ && at(*this, a, y) == at(prev, a, y)) ++a;
        if (a == w_) continue;
        while (b > a && at(*this, b - 1, y) == at(prev, b - 1, y)) --b;
        // (never half of a wide glyph: of the new one, or of the one it takes the place of)
        while (a > 0 && (at(*this, a, y).width == 0 || at(prev, a, y).width == 0)) --a;
        while (b < w_ && (at(*this, b, y).width == 0 || at(prev, b, y).width == 0)) ++b;
        row.clear();
        maya::placed::emit_row(row, std::span<const Cell>(cells_).subspan(static_cast<std::size_t>(y * w_ + a), static_cast<std::size_t>(b - a)), b - a, 0, 0, View{});
        out += "\x1b[" + std::to_string(row0 + y + 1) + ';' + std::to_string(a + 1);
        out.append(row, row.find('H'));  // (maya's row begins with its place, at the left edge)
    }
    if (!out.empty()) out += "\x1b[0m";
    return out;
}

void Canvas::shift(int top, int rows, int by) {
    top = std::max(top, 0);
    rows = std::min(rows, h_ - top);
    const auto line = [&](int y) { return cells_.begin() + static_cast<std::ptrdiff_t>(y) * w_; };
    const Cell blank{U' ', 1, Style{proto::kDefaultColor, proto::kDefaultColor}};
    const int n = std::min(std::abs(by), std::max(rows, 0));
    if (n == 0) return;
    if (by > 0) {
        std::move_backward(line(top), line(top + rows - n), line(top + rows));
        std::fill(line(top), line(top + n), blank);
    } else {
        std::move(line(top + n), line(top + rows), line(top));
        std::fill(line(top + rows - n), line(top + rows), blank);
    }
}

}  // namespace zero::ui
