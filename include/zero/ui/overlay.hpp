#pragma once
// zero's overlays, drawn with maya. Plain types in, terminal bytes out: no
// maya type leaks into this header, so only ui/*.cpp pay maya's compile cost.

#include <string>
#include <string_view>
#include <vector>

#include "zero/proto/protocol.hpp"

namespace zero::ui {

/// `zero ls`: a table for a terminal `width` wide.
[[nodiscard]] std::string table(const proto::Sessions& s, int width, std::int64_t now_ms);

}  // namespace zero::ui
