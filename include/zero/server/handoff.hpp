#pragma once
// The hand-off: a running server passes its windows, its shells' terminals
// and its socket to another zero binary -- `zero restart-server`, or a client
// of another version asking (proto::kUpgradeMagic). exec() keeps the process,
// so the shells stay its children, and every descriptor not marked
// close-on-exec; this is the rest: what each tab held, and which descriptor
// is whose.
//
// FROZEN: any zero reads the hand-off any other zero writes. Records are
// `<key> <length>\n<bytes>\n`; a key is never removed or given a new meaning,
// new keys may be added (a reader skips what it doesn't know), and `end`
// closes the file (a truncated one is refused). Screens travel as terminal
// bytes -- toe's painting of the tab, history, modes and cursor -- the one
// encoding every version of zero already parses.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "zero/proto/protocol.hpp"

namespace zero::handoff {

inline constexpr std::string_view kHeader = "zero-handoff 1\n";

struct Tab {
    proto::SavedTab saved;   // where, what, its screen (terminal bytes), its place among the panes
    std::int64_t pid = -1;          // the shell (a child of this process)
    int fd = -1;             // its terminal's master side; -1: start a new shell
    std::uint32_t id = 0;    // (the writer's own tab id, for the writer; not in the file)
};
struct Window {
    std::string name, term, colorterm;
    std::uint32_t active = 0;  // index into tabs
    std::vector<Tab> tabs;
    proto::SavedRecent recent;  // keys `used`, `place` (added later: older zeros skip them)
};
struct State {
    int listen_fd = -1;  // the listening socket
    int lock_fd = -1;    // the one-server-per-socket lock (flock'd)
    std::vector<Window> windows;
};

[[nodiscard]] std::string encode(const State& s);
/// nullopt: not a hand-off, or cut short.
[[nodiscard]] std::optional<State> decode(std::string_view bytes);

}  // namespace zero::handoff
