#pragma once
// Text that came from somewhere else (a window's name, a folder, a program's
// title) and is about to be written into a terminal: never a control.

#include <string>
#include <string_view>

namespace zero::text {

/// `s` with every control character a terminal would act on -- C0 (ESC, BEL,
/// tab, newline...), DEL, and C1 as UTF-8 (U+0080..U+009F) -- turned into a
/// space, so a name can't end an escape sequence early and start its own.
[[nodiscard]] inline std::string plain(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (c < 0x20 || c == 0x7f) {
            out.push_back(' ');
        } else if (c == 0xC2 && i + 1 < s.size() && static_cast<unsigned char>(s[i + 1]) >= 0x80 &&
                   static_cast<unsigned char>(s[i + 1]) <= 0x9f) {
            out.push_back(' ');
            ++i;
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

}  // namespace zero::text
