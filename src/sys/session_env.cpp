// A tab's shell belongs to the terminal you sit at, not to whatever started
// the server: a server first started over ssh has no display, and every tab
// of it would be a shell in which no GUI program starts and no image pastes
// (wl-paste, xclip), for as long as the server lives.
//
//   - a new shell starts with the environment of the terminal that asked for
//     it, whole, as in a window of that terminal (terminal_env);
//   - one that runs already is told when you come back from another terminal:
//     what names the desktop, the login session and the terminal itself
//     (is_session_var) is kept in a small file by the socket (session_script),
//     and the shell's hook reads it before a command when it changed
//     (shell_hooks.cpp). `zero env` prints it, for a shell with no hook.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <map>

#include <maya/runtime.hpp>

#include "zero/sys/sys.hpp"

#if !MAYA_OS_WINDOWS
extern "C" char** environ;
#endif

namespace zero::sys {

namespace {

std::string_view name_of(std::string_view kv) { return kv.substr(0, kv.find('=')); }

/// A shell's own, or zero's own business: never handed on.
bool stays_behind(std::string_view n) {
    static constexpr std::array<std::string_view, 23> own = {
        "SHLVL", "PWD", "OLDPWD", "_", "LINES", "COLUMNS",  // the shell sets them itself
        "TERM", "COLORTERM",                                // said on their own (Hello)
        "XDG_ACTIVATION_TOKEN", "DESKTOP_STARTUP_ID",       // good once, for the window zero runs in
        "ZERO_WINDOW", "ZERO_RESUME", "ZERO_TTY", "ZERO_RECONNECTS", "ZERO_UMASK", "ZERO_ENV", "ZERO_ZDOTDIR",
        "ZERO_NESTED", "ZERO_PREFIX", "ZERO_SESSION", "ZERO_SESSION_BASE", "ZERO_TRACE_START", "ZERO_SLOW_LOG"};
    return std::ranges::find(own, n) != own.end();
}

bool plain_name(std::string_view n) {
    return !n.empty() && !(n[0] >= '0' && n[0] <= '9') && std::ranges::all_of(n, [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    });
}

/// A value every shell reads back the same between single quotes.
bool plain_value(std::string_view v) {
    return v.size() <= 4096 && std::ranges::none_of(v, [](char c) { return c == '\'' || c == '\\' || static_cast<unsigned char>(c) < 0x20 || c == 0x7f; });
}

/// Told even when it isn't there: left over from the terminal before, it would mislead.
/// (COLORTERM isn't in terminal_env: the server says it, the same for every tab.)
constexpr std::array<std::string_view, 17> kAlways = {
    "DISPLAY", "WAYLAND_DISPLAY", "XAUTHORITY", "XDG_SESSION_TYPE", "XDG_SESSION_ID", "XDG_CURRENT_DESKTOP",
    "DBUS_SESSION_BUS_ADDRESS", "SSH_AUTH_SOCK", "SSH_CONNECTION", "SSH_CLIENT", "SSH_TTY", "HYPRLAND_INSTANCE_SIGNATURE",
    "SWAYSOCK", "TERM_PROGRAM", "TERM_PROGRAM_VERSION", "KITTY_WINDOW_ID", "COLORTERM"};

}  // namespace

bool is_session_var(std::string_view n) {
    static constexpr std::array<std::string_view, 23> names = {
        "XDG_SESSION_CLASS", "XDG_SESSION_DESKTOP", "XDG_RUNTIME_DIR", "XDG_SEAT", "XDG_VTNR", "XDG_BACKEND", "XDG_MENU_PREFIX",
        "DESKTOP_SESSION", "SSH_AGENT_PID", "I3SOCK", "NIRI_SOCKET", "LABWC_PID", "WAYFIRE_SOCKET",
        "WINDOWID", "MOZ_ENABLE_WAYLAND", "NVD_BACKEND", "LIBVA_DRIVER_NAME", "VDPAU_DRIVER", "GNOME_SETUP_DISPLAY",
        "KDE_FULL_SESSION", "KDE_SESSION_VERSION", "SESSION_MANAGER", "VTE_VERSION"};
    if (std::ranges::find(kAlways, n) != kAlways.end() || std::ranges::find(names, n) != names.end()) return true;
    if (n.ends_with("PATH") || n.ends_with("_DIRS")) return false;  // (your setup, not where you sit)
    static constexpr std::array<std::string_view, 15> starts = {"GDK_", "QT_", "SDL_", "XCURSOR_", "HYPRCURSOR_", "HYPRLAND_", "CLUTTER_",
                                                                "ELECTRON_", "_JAVA_AWT_", "__GL_", "__GLX_", "KITTY_", "GHOSTTY_",
                                                                "ALACRITTY_", "ITERM_"};
    if (n.starts_with("WEZTERM_")) return !n.starts_with("WEZTERM_SHELL_");
    return std::ranges::any_of(starts, [&](std::string_view s) { return n.starts_with(s); });
}

std::vector<std::string> terminal_env() {
    std::vector<std::string> out;
#if !MAYA_OS_WINDOWS
    std::size_t bytes = 0;
    for (char** e = environ; e && *e; ++e) {
        const std::string_view kv{*e};
        if (kv.find('=') == kv.npos || kv[0] == '=' || stays_behind(name_of(kv))) continue;
        // (bash's exported functions may go: `BASH_FUNC_f%%=() {...`. What's
        // longer than a frame should carry stays)
        if (kv.size() > (128u << 10) || bytes + kv.size() > (1u << 20)) continue;
        bytes += kv.size();
        out.emplace_back(kv);
    }
#endif
    return out;
}

std::string session_script(const std::vector<std::string>& env, std::set<std::string>& told) {
    std::map<std::string, std::string> now;
    for (const auto& kv : env) {
        const std::string_view n = name_of(kv);
        if (n.size() == kv.size() || !is_session_var(n) || !plain_name(n)) continue;
        if (const std::string_view v = std::string_view(kv).substr(n.size() + 1); plain_value(v)) now.emplace(n, v);
    }
    for (const auto n : kAlways) told.emplace(n);
    for (const auto& [n, _] : now) told.insert(n);  // (once told, its absence is news too)
    std::string body;
    for (const auto& n : told) {
        const auto it = now.find(n);
        body += "__zero_env " + n + (it == now.end() ? std::string{} : " '" + it->second + "'") + "\n";
    }
    return body;
}

std::string session_file(std::string_view script) {
    std::uint64_t h = 14695981039346656037ull;  // (FNV-1a: the first line says which one this is)
    for (const char c : script) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    char id[24];
    std::snprintf(id, sizeof id, "# %016llx\n", static_cast<unsigned long long>(h));
    return id + std::string(script);
}

std::string session_path() {
#if MAYA_OS_WINDOWS
    return {};
#else
    const auto sock = socket_path();
    return sock ? *sock + ".session" : std::string{};
#endif
}

}  // namespace zero::sys
