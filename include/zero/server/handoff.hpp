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
// closes the file (a truncated one is refused). A tab's screen travels twice:
// `packed`, toe's own cells (toe/term/pack.hpp) -- its whole history, read
// back without parsing -- and `screen`, terminal bytes every version of zero
// already parses (its screen: what an older zero brings back).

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
    // Added later (older zeros skip these keys; a missing one is its default).
    // (`screen` carries a full-screen program's screen over the one under it.)
    std::string blocks;      // `blocks`: the shell's commands (OSC 133): "id prompt input output end col exit start end_ms|cwd\n" each
    std::uint8_t zone = 0;   // `zone`: where the shell is (toe::term::ShellZone)
    std::string osc7;        // `osc7`: the folder the shell last reported
    std::string program;     // `program`: what runs in front
    std::string pending;     // `pending`: keys typed, not yet taken by the shell
    std::int64_t created_ms = 0, active_ms = 0, unseen_ms = 0, left_ms = 0;  // `created` `active` `unseen` `left`
    std::uint8_t bell = 0, done = 0, focused = 0, zoom = 0;  // `bell` `done` `focused` (this pane has the keys) `zoom`
    std::uint64_t seen_command = 0;  // `seen`
    std::int32_t focus_leaf = -1;    // `focus`: the focused frame, by its place among the tab's frames
    proto::Size area{};      // `area_cols` `area_rows`: a split tab's space
    // `packed`: the whole tab -- history, screen, modes, a full-screen
    // program's screen -- as a toe pack (toe/term/pack.hpp): read back without
    // parsing. A zero that knows it takes this; one that doesn't, `screen`
    // (then just the tab's screen, as text: its history stays with the pack).
    std::string packed;
};
struct Window {
    std::string name, term, colorterm;
    std::uint32_t active = 0;  // index into tabs
    std::vector<Tab> tabs;
    proto::SavedRecent recent;  // keys `used`, `place`, `running` (added later: older zeros skip them)
    std::int32_t previous = -1; // `previous`: index of the last tab (⌃B l)
    std::int64_t created_ms = 0, left_ms = 0;  // `created` `left`
    std::int32_t awaited = 0;   // `awaited`: terminals coming back to this window (its shells' output waits for them)
};
struct State {
    int listen_fd = -1;  // the listening socket
    int lock_fd = -1;    // the one-server-per-socket lock (flock'd)
    std::vector<Window> windows;
    int resuming = 0;    // `resuming`: terminals coming back in place (the shells' output waits for them)
};

[[nodiscard]] std::string encode(const State& s);
/// nullopt: not a hand-off, or cut short.
[[nodiscard]] std::optional<State> decode(std::string_view bytes);

}  // namespace zero::handoff
