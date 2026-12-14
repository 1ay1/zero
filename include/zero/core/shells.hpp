#pragma once
// Is a program a shell? One answer for the server (tab labels, what runs
// in a tab) and the client's views (status, closing a busy tab), on every
// platform -- so a tab running the shell you picked in Settings reads as a
// shell at its prompt, whichever shell that is.

#include <string_view>

namespace zero {

namespace detail {
[[nodiscard]] constexpr char lower(char c) noexcept { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
[[nodiscard]] constexpr bool iequal(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (lower(a[i]) != lower(b[i])) return false;
    return true;
}
}  // namespace detail

/// `name` (a program's name, or a path's last part; ".exe" or not) is a
/// shell. "" counts: nothing known in front means the tab's own shell.
[[nodiscard]] constexpr bool is_shell_name(std::string_view name) noexcept {
    if (name.size() > 4 && detail::iequal(name.substr(name.size() - 4), ".exe")) name.remove_suffix(4);
    if (name.starts_with('-')) name.remove_prefix(1);  // a login shell's argv[0]: "-zsh"
    constexpr std::string_view shells[] = {
        "bash", "zsh",  "fish", "sh",   "dash",       "nu",          "elvish",  "xonsh", "ksh", "mksh", "tcsh", "csh",
        "pwsh", "powershell", "cmd", "wsl", "clink", "OpenConsole", "conhost",
    };
    if (name.empty()) return true;
    for (const auto s : shells)
        if (detail::iequal(name, s)) return true;
    return false;
}

}  // namespace zero
