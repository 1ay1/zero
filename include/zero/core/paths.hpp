#pragma once
// Paths as zero shows them: a folder's last part, ~ for home, either slash
// (Windows takes both), and the wall clock. Pure string work plus the one
// fact it needs from the OS (home), so the server's pure program and the
// client's views agree on every platform.

#include <ctime>
#include <string>
#include <string_view>

#include <maya/core/target.hpp>

namespace zero::paths {

[[nodiscard]] constexpr bool is_sep(char c) noexcept {
#if MAYA_OS_WINDOWS
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

/// The last separator in `p`, or npos.
[[nodiscard]] constexpr std::size_t last_sep(std::string_view p) noexcept {
    for (std::size_t i = p.size(); i-- > 0;)
        if (is_sep(p[i])) return i;
    return std::string_view::npos;
}

/// The next separator at or after `from`, or npos.
[[nodiscard]] constexpr std::size_t next_sep(std::string_view p, std::size_t from = 0) noexcept {
    for (std::size_t i = from; i < p.size(); ++i)
        if (is_sep(p[i])) return i;
    return std::string_view::npos;
}

/// `p` without separators at its end (but "/" and "C:\" stay).
[[nodiscard]] constexpr std::string_view trim_seps(std::string_view p) noexcept {
    while (p.size() > 1 && is_sep(p.back()) && !(p.size() == 3 && p[1] == ':')) p.remove_suffix(1);
    return p;
}

/// The user's home directory ("" when there's none).
[[nodiscard]] const std::string& home();

/// `p` with the home directory as "~" (and the rest of it as written).
[[nodiscard]] std::string tilde(std::string p);

/// Is `p` the home directory?
[[nodiscard]] bool is_home(std::string_view p);

/// The local time of `t` (thread-safe, on every OS).
[[nodiscard]] std::tm local_time(std::time_t t);

/// The path part of a file:// link (from its first slash: %20 -> a space, no
/// query, no fragment, C:/... on Windows) as a file the desktop would SHOW
/// (a folder, a text, a picture) -- "" when it goes by a name that is run
/// instead (a program, a script, a launcher), or isn't plainly a file here.
/// A link is something a program printed: clicking one never starts anything.
[[nodiscard]] std::string link_file(std::string_view link, bool windows = MAYA_OS_WINDOWS != 0);

}  // namespace zero::paths
