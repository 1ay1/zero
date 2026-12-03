#pragma once
// zero's colours: one live Palette every view draws with, and the themes it
// can come from -- zero's own (Catppuccin Mocha, what zero always was) and
// every scheme maya ships (615 of them, from iTerm2-Color-Schemes).
//
// A maya scheme states a terminal palette's meaning (background, text,
// red/green/yellow/blue/magenta/cyan); zero's UI wants Catppuccin's shape --
// three receding grounds (base, mantle, crust), a ramp of greys from the
// ground to the text (surface0..subtext1) and named accents. palette_of()
// derives that shape from any scheme by blending, so a light scheme gets a
// light UI with the same depth, and every accent is nudged until it reads
// on the background.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace zero::ui {

struct Palette {
    std::uint32_t crust, mantle, base, surface0, surface1, surface2, overlay0, overlay1, subtext0, subtext1, text;
    std::uint32_t mauve, lavender, blue, sapphire, teal, green, yellow, peach, red, pink;
    bool dark = true;
    constexpr bool operator==(const Palette&) const = default;
};

struct ThemeInfo {
    std::string name;  // as its author calls it: "Catppuccin Mocha"
    std::string slug;  // as the settings file says it: catppuccin-mocha
    bool dark = true;
};

/// Every theme, zero's own first, then maya's by name.
[[nodiscard]] const std::vector<ThemeInfo>& themes();
/// The theme the slug names (-1: none does).
[[nodiscard]] int theme_index(std::string_view slug);
/// Theme `i`'s palette (out of range: zero's own).
[[nodiscard]] Palette palette_of(int i);
/// The scheme's own colours, for a swatch strip: background, text, then
/// red, green, yellow, blue, magenta, cyan.
[[nodiscard]] std::vector<std::uint32_t> swatch_of(int i);

/// What the UI draws with right now. Views read it through `pal()`.
[[nodiscard]] const Palette& pal();
void use_palette(const Palette& p);

/// Mix two colours (t = 0: a, 1: b), and two palettes slot by slot.
[[nodiscard]] std::uint32_t mix(std::uint32_t a, std::uint32_t b, float t);
[[nodiscard]] Palette blend(const Palette& a, const Palette& b, float t);

/// The accent setting's colour in a palette (mauve, blue, ...) and the one
/// its gradient runs into.
struct AccentPair {
    std::uint32_t a, b;
};
[[nodiscard]] AccentPair accent_in(const Palette& p, std::string_view name);

}  // namespace zero::ui
