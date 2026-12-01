#pragma once
// Fuzzy matching for the session switcher: subsequence match with a score
// that rewards consecutive runs and word starts (fzf-style, tiny).

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace zero::ui {

struct Match {
    int score = 0;
    std::vector<std::uint16_t> positions;  // byte offsets of matched characters
};

[[nodiscard]] constexpr char lower(char c) noexcept { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

[[nodiscard]] constexpr std::optional<Match> fuzzy(std::string_view hay, std::string_view needle) {
    Match m;
    if (needle.empty()) return m;
    std::size_t h = 0;
    int run = 0;
    for (const char n : needle) {
        if (n == ' ') continue;
        bool found = false;
        for (; h < hay.size(); ++h) {
            if (lower(hay[h]) != lower(n)) {
                run = 0;
                continue;
            }
            const bool word_start = h == 0 || hay[h - 1] == '-' || hay[h - 1] == '_' || hay[h - 1] == '/' ||
                                    hay[h - 1] == ' ' || hay[h - 1] == '.';
            m.score += 1 + run * 4 + (word_start ? 6 : 0) + (hay[h] == n ? 1 : 0);
            m.positions.push_back(static_cast<std::uint16_t>(h));
            ++run;
            ++h;
            found = true;
            break;
        }
        if (!found) return std::nullopt;
    }
    m.score -= static_cast<int>(hay.size()) / 8;  // shorter names win ties
    if (hay.size() == needle.size()) m.score += 20;
    return m;
}

static_assert(fuzzy("zero", "zr").has_value());
static_assert(!fuzzy("zero", "rz").has_value());
static_assert(fuzzy("api-server", "as")->score > fuzzy("bastion", "as")->score);

}  // namespace zero::ui
