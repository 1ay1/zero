#include "zero/core/paths.hpp"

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
/// Does `p` start with the home directory, as a whole folder?
std::size_t home_prefix(std::string_view p) {
    const std::string& h = home();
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
