#include "zero/core/paths.hpp"

#include <filesystem>
#include <system_error>

#include <maya/runtime.hpp>

namespace zero::paths {

const std::string& home() {
    static const std::string h = [] {
        std::string s = maya::platform::home_dir();
        return std::string(trim_seps(s));
    }();
    return h;
}

namespace {
/// The home directory as the file system resolves it (symlinks followed):
/// a shell there reports this one -- on macOS a HOME under /tmp or /var is
/// really under /private -- and it's home all the same. "" if no different.
const std::string& real_home() {
    static const std::string r = [] {
        if (home().empty()) return std::string{};
        std::error_code ec;
        const auto c = std::filesystem::canonical(home(), ec);
        if (ec) return std::string{};
        std::string s(trim_seps(c.string()));
        return s == home() ? std::string{} : s;
    }();
    return r;
}

/// Does `p` start with `h`, as a whole folder? Its length if so, else 0.
std::size_t prefix_of(std::string_view p, const std::string& h) {
    if (h.empty() || p.size() < h.size()) return 0;
    for (std::size_t i = 0; i < h.size(); ++i) {
        char a = p[i], b = h[i];
        if (is_sep(a) && is_sep(b)) continue;
#if MAYA_OS_WINDOWS  // (case-insensitive file system)
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a + 32);
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b + 32);
#endif
        if (a != b) return 0;
    }
    if (p.size() > h.size() && !is_sep(p[h.size()])) return 0;
    return h.size();
}

/// Does `p` start with the home directory (as written, or its real path)?
std::size_t home_prefix(std::string_view p) {
    if (const std::size_t n = prefix_of(p, home())) return n;
    return prefix_of(p, real_home());
}
}  // namespace

std::string tilde(std::string p) {
    if (const std::size_t n = home_prefix(p)) return "~" + p.substr(n);
    return p;
}

bool is_home(std::string_view p) {
    p = trim_seps(p);
    return !home().empty() && home_prefix(p) == p.size();
}

std::tm local_time(std::time_t t) {
    std::tm out{};
#if MAYA_OS_WINDOWS
    ::localtime_s(&out, &t);
#else
    ::localtime_r(&t, &out);
#endif
    return out;
}

}  // namespace zero::paths
