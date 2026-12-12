#pragma once
// zero's colours: one live Palette every view draws with -- zero's own,
// Catppuccin Mocha -- plus the accent setting's pick from it.

#include <cstdint>
#include <string_view>

namespace zero::ui {

struct Palette {
    std::uint32_t crust, mantle, base, surface0, surface1, surface2, overlay0, overlay1, subtext0, subtext1, text;
    std::uint32_t mauve, lavender, blue, sapphire, teal, green, yellow, peach, red, pink;
    bool dark = true;
    constexpr bool operator==(const Palette&) const = default;
};

/// zero's palette: Catppuccin Mocha.
[[nodiscard]] Palette zero_palette();

/// What the UI draws with right now. Views read it through `pal()`.
[[nodiscard]] const Palette& pal();
void use_palette(const Palette& p);

/// Mix two colours (t = 0: a, 1: b).
[[nodiscard]] std::uint32_t mix(std::uint32_t a, std::uint32_t b, float t);

/// The accent setting's colour in a palette (mauve, blue, ...) and the one
/// its gradient runs into.
struct AccentPair {
    std::uint32_t a, b;
};
[[nodiscard]] AccentPair accent_in(const Palette& p, std::string_view name);

}  // namespace zero::ui
