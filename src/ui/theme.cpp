// zero's colours: Catppuccin Mocha, the one look zero has. See theme.hpp.

#include "zero/ui/theme.hpp"

#include <algorithm>
#include <cmath>

namespace zero::ui {

namespace {

constexpr Palette kZero{
    .crust = 0x11111b, .mantle = 0x181825, .base = 0x1e1e2e, .surface0 = 0x313244, .surface1 = 0x45475a,
    .surface2 = 0x585b70, .overlay0 = 0x6c7086, .overlay1 = 0x7f849c, .subtext0 = 0xa6adc8, .subtext1 = 0xbac2de,
    .text = 0xcdd6f4, .mauve = 0xcba6f7, .lavender = 0xb4befe, .blue = 0x89b4fa, .sapphire = 0x74c7ec,
    .teal = 0x94e2d5, .green = 0xa6e3a1, .yellow = 0xf9e2af, .peach = 0xfab387, .red = 0xf38ba8, .pink = 0xf5c2e7,
    .dark = true,
};

Palette g_live = kZero;

}  // namespace

Palette zero_palette() { return kZero; }

const Palette& pal() { return g_live; }
void use_palette(const Palette& p) { g_live = p; }

std::uint32_t mix(std::uint32_t a, std::uint32_t b, float t) {
    t = std::clamp(t, 0.f, 1.f);
    const auto ch = [&](int sh) {
        const float x = static_cast<float>(a >> sh & 255), y = static_cast<float>(b >> sh & 255);
        return static_cast<std::uint32_t>(std::lround(x + (y - x) * t)) << sh;
    };
    return ch(16) | ch(8) | ch(0);
}

AccentPair accent_in(const Palette& p, std::string_view name) {
    if (name == "blue") return {p.blue, p.sapphire};
    if (name == "teal") return {p.teal, p.green};
    if (name == "green") return {p.green, p.teal};
    if (name == "peach") return {p.peach, p.yellow};
    if (name == "pink") return {p.pink, p.mauve};
    if (name == "red") return {p.red, mix(p.red, p.pink, 0.5f)};
    if (name == "lavender") return {p.lavender, p.blue};
    return {p.mauve, p.pink};
}

}  // namespace zero::ui
