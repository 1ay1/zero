#include "zero/core/paths.hpp"

#include <algorithm>
#include <filesystem>
#include <iterator>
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

std::string link_file(std::string_view link, bool windows) {
    link = link.substr(0, link.find_first_of("?#"));
    std::string out;
    const auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : (c | 0x20) >= 'a' && (c | 0x20) <= 'f' ? (c | 0x20) - 'a' + 10 : -1; };
    for (std::size_t i = 0; i < link.size(); ++i) {
        if (link[i] == '%' && i + 2 < link.size() && hex(link[i + 1]) >= 0 && hex(link[i + 2]) >= 0) {
            out += static_cast<char>(hex(link[i + 1]) * 16 + hex(link[i + 2]));
            i += 2;
        } else {
            out += link[i];
        }
    }
    // (a NUL ends the name for the system, not for us: x.desktop%00.txt)
    if (std::ranges::any_of(out, [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; })) return {};
    const auto sep = [&](char c) { return c == '/' || (windows && c == '\\'); };
    if (windows) {
        if (out.size() > 2 && sep(out[0]) && out[2] == ':') out.erase(0, 1);
        if (out.size() > 1 && sep(out[0]) && sep(out[1])) return {};       // \\server\share: asking for it signs you in there
        if (out.find(':', 2) != out.npos) return {};                       // a stream of a file: x.exe::$DATA
    }
    std::string_view name = out;
    while (!name.empty() && sep(name.back())) name.remove_suffix(1);     // ("Foo.app/")
    if (windows && !name.empty() && (name.back() == '.' || name.back() == ' ')) return {};  // (dropped there: "x.exe." is x.exe)
    for (std::size_t i = name.size(); i-- > 0;)
        if (sep(name[i])) {
            name.remove_prefix(i + 1);
            break;
        }
    const auto dot = name.rfind('.');
    if (dot == name.npos || dot == 0) return out;
    std::string ext(name.substr(dot));
    for (char& c : ext) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    static constexpr std::string_view runs[] = {
        ".desktop", ".appimage", ".jar", ".jnlp", ".run", ".command", ".tool", ".app", ".terminal", ".workflow", ".action", ".scpt",
        ".scptd", ".applescript", ".pkg", ".exe", ".com", ".bat", ".cmd", ".scr", ".pif", ".msi", ".msp", ".msc", ".ps1",
        ".vbs", ".vbe", ".jse", ".wsf", ".wsh", ".hta", ".lnk", ".url", ".reg", ".cpl", ".scf"};
    static constexpr std::string_view runs_windows[] = {  // (run by what they're associated with there)
        ".js", ".py", ".pyw", ".pl", ".rb", ".sh", ".gadget", ".application", ".appref-ms", ".appx", ".appxbundle", ".msix",
        ".msixbundle", ".appinstaller", ".settingcontent-ms", ".library-ms", ".search-ms", ".chm", ".inf", ".wsc", ".sct", ".mst",
        ".ps1xml", ".psc1", ".diagcab", ".xll", ".iso", ".img", ".vhd", ".vhdx"};
    if (std::ranges::find(runs, std::string_view(ext)) != std::end(runs)) return {};
    if (windows && std::ranges::find(runs_windows, std::string_view(ext)) != std::end(runs_windows)) return {};
    return out;
}

}  // namespace zero::paths
