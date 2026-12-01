#pragma once
// Strong identifiers. A SessionId is not a ClientId is not a pid: each is its
// own type, so the compiler rejects "attached client 3 to session 3" mix-ups.

#include <compare>
#include <cstdint>
#include <functional>
#include <string_view>

namespace zero {

template <class Tag, class Rep = std::uint32_t>
struct Id {
    using rep_type = Rep;
    using tag_type = Tag;
    Rep v{};

    constexpr Id() = default;
    constexpr explicit Id(Rep value) noexcept : v{value} {}
    constexpr auto operator<=>(const Id&) const = default;
    [[nodiscard]] constexpr explicit operator bool() const noexcept { return v != Rep{}; }
};

template <class T> inline constexpr bool is_id_v = false;
template <class Tag, class Rep> inline constexpr bool is_id_v<Id<Tag, Rep>> = true;

struct SessionTag;
struct ClientTag;
using SessionId = Id<SessionTag>;
using ClientId  = Id<ClientTag>;

static_assert(!std::is_convertible_v<SessionId, ClientId>, "ids must not convert");
static_assert(sizeof(SessionId) == sizeof(std::uint32_t));

}  // namespace zero

template <class Tag, class Rep>
struct std::hash<zero::Id<Tag, Rep>> {
    std::size_t operator()(zero::Id<Tag, Rep> id) const noexcept { return std::hash<Rep>{}(id.v); }
};
