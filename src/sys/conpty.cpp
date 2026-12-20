// The pseudoconsole host zero carries on Windows: Microsoft's OpenConsole.exe
// (Microsoft.Windows.Console.ConPTY, MIT -- what Windows Terminal and WezTerm
// ship), embedded in zero.exe and extracted once per version to
// %LOCALAPPDATA%\zero\conpty\<version>\.
//
// Why: the inbox conhost (kernel32's CreatePseudoConsole) keeps a program's
// questions to its terminal for itself. Colour queries (OSC 10/11/4) die
// there, so a TUI in a tab never learns your background: its fades and tints
// go to the wrong colour, or none. It answers DA1 itself, too, and repaints
// the whole viewport on a resize. OpenConsole passes all of that through to
// zero's emulator, which answers with your terminal's own colours.
//
// No OS header: #embed for the bytes, std::filesystem for the file, and maya
// (platform::set_pseudoconsole_host) for the rest. Built without the package
// (no network at configure, or not Windows): the inbox host, as before.

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "zero/sys/sys.hpp"

namespace zero::sys {

#if MAYA_OS_WINDOWS && defined(ZERO_CONPTY_VERSION) && defined(ZERO_OPENCONSOLE)

namespace {

constexpr unsigned char kOpenConsole[] = {
#embed ZERO_OPENCONSOLE
};

std::filesystem::path u8(const std::string& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); }

bool holds_ours(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    const std::vector<char> have{std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
    return have.size() == sizeof kOpenConsole && std::equal(have.begin(), have.end(), reinterpret_cast<const char*>(kOpenConsole));
}

/// The embedded host on disk, checked byte for byte; "" if it can't be had.
std::string extracted() {
    std::error_code ec;
    const std::filesystem::path dir = u8(join(join(state_dir(), "conpty"), ZERO_CONPTY_VERSION));
    const std::filesystem::path exe = dir / "OpenConsole.exe";
    if (holds_ours(exe)) return join(join(join(state_dir(), "conpty"), ZERO_CONPTY_VERSION), "OpenConsole.exe");
    std::filesystem::create_directories(dir, ec);
    const std::filesystem::path tmp = dir / ("OpenConsole.exe." + std::to_string(current_pid()) + ".tmp");
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(kOpenConsole), sizeof kOpenConsole);
        if (!f) {
            f.close();
            std::filesystem::remove(tmp, ec);
            return {};
        }
    }
    std::filesystem::rename(tmp, exe, ec);  // (another zero may have just put it there: theirs is checked below)
    if (ec) std::filesystem::remove(tmp, ec);
    return holds_ours(exe) ? join(join(join(state_dir(), "conpty"), ZERO_CONPTY_VERSION), "OpenConsole.exe") : std::string{};
}

}  // namespace

void use_bundled_conpty() {
    static const bool once = [] {
        if (const char* e = std::getenv("ZERO_CONPTY"); e && std::string_view(e) == "inbox") return true;
        maya::platform::set_pseudoconsole_host(extracted());
        return true;
    }();
    (void)once;
}

#else

void use_bundled_conpty() {}

#endif

}  // namespace zero::sys
