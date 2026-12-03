// zero's themes: Catppuccin Mocha (zero's own) and every scheme maya ships,
// each derived into the Palette shape the views draw with. See theme.hpp.

#include "zero/ui/theme.hpp"

#include <algorithm>
#include <cmath>

#include <maya/style/schemes.hpp>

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

std::uint32_t rgb(const maya::LitColor& c) {
    return (std::uint32_t{c.r()} << 16) | (std::uint32_t{c.g()} << 8) | c.b();
}

double lin(std::uint32_t ch) {
    const double v = static_cast<double>(ch) / 255.0;
    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}
double luma(std::uint32_t c) { return 0.2126 * lin(c >> 16 & 255) + 0.7152 * lin(c >> 8 & 255) + 0.0722 * lin(c & 255); }
double contrast(std::uint32_t a, std::uint32_t b) {
    const double x = luma(a), y = luma(b);
    return (std::max(x, y) + 0.05) / (std::min(x, y) + 0.05);
}

/// `c`, moved toward `to` just far enough to read on `bg`.
std::uint32_t readable(std::uint32_t c, std::uint32_t bg, std::uint32_t to, double want) {
    for (int k = 0; k <= 10 && contrast(c, bg) < want; ++k) c = mix(c, to, 0.12f);
    return c;
}

std::string slug_of(std::string_view name) {
    std::string s;
    for (const char ch : name) {
        if (ch == '+') s += s.empty() || s.back() == '-' ? "plus" : "-plus";
        else if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) s += ch;
        else if (ch >= 'A' && ch <= 'Z') s += static_cast<char>(ch + 32);
        else if (!s.empty() && s.back() != '-') s += '-';
    }
    while (!s.empty() && s.back() == '-') s.pop_back();
    return s;
}

const maya::Theme* scheme(int i) {
    if (i < 1 || i > static_cast<int>(std::size(maya::theme::schemes))) return nullptr;
    return maya::theme::schemes[static_cast<std::size_t>(i - 1)].theme;
}

Palette derive(const maya::Theme& t) {
    const std::uint32_t bg = rgb(t.background), fg = rgb(t.text);
    Palette p{};
    p.dark = luma(bg) < luma(fg);
    p.base = bg;
    p.text = fg;
    // the grounds recede toward black (a light scheme's too, gently); on a
    // black background there is nothing darker, so the bar lifts instead
    if (p.dark && luma(bg) < 0.012) {
        p.mantle = mix(bg, fg, 0.05f);
        p.crust = mix(bg, 0x000000, 0.5f);
    } else {
        p.mantle = mix(bg, 0x000000, p.dark ? 0.2f : 0.035f);
        p.crust = mix(bg, 0x000000, p.dark ? 0.45f : 0.07f);
    }
    // the ramp from the ground to the text, at Catppuccin's own steps
    p.surface0 = mix(bg, fg, 0.11f);
    p.surface1 = mix(bg, fg, 0.22f);
    p.surface2 = mix(bg, fg, 0.33f);
    p.overlay0 = mix(bg, fg, 0.45f);
    p.overlay1 = mix(bg, fg, 0.55f);
    p.subtext0 = mix(bg, fg, 0.78f);
    p.subtext1 = mix(bg, fg, 0.89f);
    // the accents: what the scheme says, then what lies between
    const auto rd = [&](std::uint32_t c) { return readable(c, bg, fg, 2.6); };
    p.red = rd(rgb(t.error));
    p.green = rd(rgb(t.success));
    p.yellow = rd(rgb(t.warning));
    p.blue = rd(rgb(t.primary));
    p.mauve = rd(rgb(t.accent));
    p.teal = rd(rgb(t.info));
    p.pink = rd(mix(p.mauve, p.red, 0.35f));
    p.peach = rd(mix(p.red, p.yellow, 0.5f));
    p.lavender = rd(mix(p.blue, p.mauve, 0.45f));
    p.sapphire = rd(mix(p.blue, p.teal, 0.5f));
    return p;
}

}  // namespace

const std::vector<ThemeInfo>& themes() {
    static const std::vector<ThemeInfo> all = [] {
        std::vector<ThemeInfo> v;
        v.push_back({"zero", "zero", true});
        for (const auto& s : maya::theme::schemes) {
            ThemeInfo ti{s.name, slug_of(s.name), luma(rgb(s.theme->background)) < luma(rgb(s.theme->text))};
            // two names that spell the same slug: the later one is told apart
            for (int n = 2; std::ranges::any_of(v, [&](const ThemeInfo& o) { return o.slug == ti.slug; }); ++n)
                ti.slug = slug_of(s.name) + "-" + std::to_string(n);
            v.push_back(std::move(ti));
        }
        return v;
    }();
    return all;
}

int theme_index(std::string_view slug) {
    const auto& t = themes();
    for (std::size_t i = 0; i < t.size(); ++i)
        if (t[i].slug == slug) return static_cast<int>(i);
    return -1;
}

Palette palette_of(int i) {
    const maya::Theme* t = scheme(i);
    return t ? derive(*t) : kZero;
}

std::vector<std::uint32_t> swatch_of(int i) {
    const maya::Theme* t = scheme(i);
    if (!t) {
        const Palette& z = kZero;
        return {z.base, z.text, z.red, z.green, z.yellow, z.blue, z.mauve, z.teal};
    }
    return {rgb(t->background), rgb(t->text),    rgb(t->error),  rgb(t->success),
            rgb(t->warning),    rgb(t->primary), rgb(t->accent), rgb(t->info)};
}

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

Palette blend(const Palette& a, const Palette& b, float t) {
    static constexpr std::uint32_t Palette::* slots[] = {
        &Palette::crust,    &Palette::mantle,   &Palette::base,     &Palette::surface0, &Palette::surface1,
        &Palette::surface2, &Palette::overlay0, &Palette::overlay1, &Palette::subtext0, &Palette::subtext1,
        &Palette::text,     &Palette::mauve,    &Palette::lavender, &Palette::blue,     &Palette::sapphire,
        &Palette::teal,     &Palette::green,    &Palette::yellow,   &Palette::peach,    &Palette::red,
        &Palette::pink};
    Palette p = t < 0.5f ? a : b;
    for (const auto s : slots) p.*s = mix(a.*s, b.*s, t);
    return p;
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
