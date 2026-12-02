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

[[nodiscard]] std::vector<Known> load_hosts();
void remember_host(const std::string& host, const std::string& window);
void forget_host(const std::string& host);
/// "just now", "5m ago", "2h ago", "3d ago".
[[nodiscard]] std::string ago_text(std::int64_t then_ms);

}  // namespace zero::client
