#pragma once

#include <cstdint>

namespace zero::frame_key {

/// The one-key label for a 1-based frame position: 1–9, then a–z (10–35).
[[nodiscard]] constexpr char32_t label(std::uint32_t position) noexcept {
    if (position >= 1 && position <= 9) return U'0' + position;
    if (position >= 10 && position <= 35) return U'a' + (position - 10);
    return 0;
}

/// The 1-based frame position for a label, or 0 when it is not one.
[[nodiscard]] constexpr std::uint32_t position(char32_t key) noexcept {
    if (key >= U'1' && key <= U'9') return static_cast<std::uint32_t>(key - U'0');
    if (key >= U'A' && key <= U'Z') key += U'a' - U'A';
    if (key >= U'a' && key <= U'z') return static_cast<std::uint32_t>(key - U'a') + 10;
    return 0;
}

}  // namespace zero::frame_key
