#pragma once
// zero's overlays, drawn with maya. Plain types in, terminal bytes out: no
// maya type leaks into this header, so only ui/*.cpp pay maya's compile cost.

#include <string>
#include <string_view>
#include <vector>

#include "zero/proto/protocol.hpp"

namespace zero::ui {

/// One row of the switcher: an existing session, or "create <query>".
struct Row {
    int session = -1;  // index into Sessions::list; -1 = the create row
    std::vector<std::uint16_t> hits;
};

/// The switcher's rows for a query, best first (current session excluded
/// from the top spot so Enter on an empty query jumps somewhere useful).
[[nodiscard]] std::vector<Row> rows(const proto::Sessions& s, std::string_view current, std::string_view query);

struct SwitcherView {
    const proto::Sessions& sessions;
    std::string_view current;
    std::string_view query;
    int selected = 0;
    bool confirm_kill = false;
    std::string_view notice;
    char prefix = 'b';
    std::int64_t now_ms = 0;
};

[[nodiscard]] std::string switcher(const SwitcherView& v, proto::Size screen);
[[nodiscard]] std::string help(proto::Size screen, char prefix);
[[nodiscard]] std::string prompt(std::string_view title, std::string_view label, std::string_view text,
                                 proto::Size screen, bool danger);
/// `zero ls`: a table for a terminal `width` wide.
[[nodiscard]] std::string table(const proto::Sessions& s, int width, std::int64_t now_ms);

}  // namespace zero::ui
