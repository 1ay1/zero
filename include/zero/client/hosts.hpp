#pragma once
// The machines you've reached with `zero ssh`, newest first: what the
// menu, find and `zero ssh` (no host) offer to take you back to.
// Kept in $XDG_STATE_HOME/zero/hosts (next to $ZERO_SOCKET when set).

#include <cstdint>
#include <string>
#include <vector>

namespace zero::client {

struct Known {
    std::string host;
    std::int64_t last_ms = 0;
    std::string window;  // the window you asked for there, if any
};

/// A window on another machine, as its `zero ls --tsv` describes it.
struct RemoteWindow {
    std::string name;
    int tabs = 0, clients = 0;
    std::int64_t active_ms = 0;
    std::vector<std::string> tabs_text;  // "label · ~/cwd", one per tab
    struct Tab {
        std::string label, cwd;
        std::vector<std::string> lines;  // its screen's last lines (newer servers send them)
    };
    std::vector<Tab> tab_info;
};
/// What we know of a machine's windows: still asking, the answer, or no answer.
struct RemoteState {
    enum class Status : std::uint8_t { asking, ok, unreachable } status = Status::asking;
    std::vector<RemoteWindow> windows;
    std::int64_t asked_ms = 0;
};
[[nodiscard]] std::vector<RemoteWindow> parse_remote(std::string_view tsv);
/// The ssh command that asks `host` for its windows, without ever prompting.
[[nodiscard]] std::vector<std::string> probe_argv(const std::string& host);

[[nodiscard]] std::vector<Known> load_hosts();
void remember_host(const std::string& host, const std::string& window);
void forget_host(const std::string& host);
/// "just now", "5m ago", "2h ago", "3d ago".
[[nodiscard]] std::string ago_text(std::int64_t then_ms);

}  // namespace zero::client
