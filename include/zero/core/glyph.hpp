// What one drawn character is: a grapheme cluster (UAX #29) -- a base code
// point and the marks that join it (an accent, a ZWJ and the emoji after it,
// the second half of a flag, a skin tone, a variation selector) -- and the
// cells it takes. toe keeps a screen's cells this way, so text that came out of
// a screen is read the same way here.
#pragma once

#include <toe/term/grapheme.hpp>
#include <toe/term/width.hpp>

#include <cstddef>
#include <iterator>
#include <string_view>

namespace zero::glyph {

struct Glyph {
    std::size_t len = 0;        // bytes the cluster takes in the text
    char32_t cp = 0;            // its base
    int width = 0;              // cells: 0 for a mark with nothing before it to join
    std::string_view marks;     // the rest of the cluster, as UTF-8
};

/// One code point of `s` at `i`: how many bytes it took (a stray byte is one).
inline std::size_t decode(std::string_view s, std::size_t i, char32_t& cp) noexcept {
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

/// The cluster at `i`, and the cells it takes (toe's own count: a family is
/// the two cells of its first person, a flag two, a letter and its accent one).
[[nodiscard]] inline Glyph next(std::string_view s, std::size_t i) noexcept {
    Glyph g;
    const std::size_t base_len = decode(s, i, g.cp);
    std::size_t at = i + base_len;
    namespace gr = toe::term::grapheme;
    gr::State st;
    st.feed(g.cp);
    char32_t marks[32];  // (a cluster longer than this is cut: nothing real is)
    std::size_t nm = 0;
    while (at < s.size() && nm < std::size(marks)) {
        char32_t cp;
        const std::size_t n = decode(s, at, cp);
        if (!gr::may_continue(cp) || st.breaks_before(cp)) break;
        st.feed(cp);
        marks[nm++] = cp;
        at += n;
    }
    g.len = at - i;
    g.marks = s.substr(i + base_len, at - i - base_len);
    const int base = toe::term::codepoint_width(g.cp);
    g.width = base <= 0 ? 0 : gr::cluster_width(g.cp, std::u32string_view(marks, nm));
    return g;
}

/// Do we draw clusters whole? True on a terminal that does (it said so: DECRQM
/// 2027). Otherwise text is drawn code point by code point -- a flag as its
/// letters, a joined emoji as the emoji it joins -- so a row takes the cells
/// zero counted whichever way the terminal reads it.
inline bool& clusters_flag() noexcept {
    static bool on = false;
    return on;
}
[[nodiscard]] inline bool clusters() noexcept { return clusters_flag(); }
inline void set_clusters(bool on) noexcept { clusters_flag() = on; }

}  // namespace zero::glyph
