#pragma once
// zero::wire — a binary codec DERIVED from the types, by C++26 reflection.
//
// There is no schema file and no hand-written serialiser. A message is a
// plain aggregate; its encoding is its fields, in declaration order:
//
//   integral / enum   fixed-width little-endian
//   bool              one byte, 0 or 1 (anything else is a decode error)
//   std::string       u32 length + bytes
//   std::vector<T>    u32 count + elements
//   std::optional<T>  u8 present + T
//   std::variant<T…>  u8 alternative index + alternative
//   aggregate         each non-static data member, recursively
//
// `Wire<T>` is the concept "T has an encoding". It's checked recursively at
// compile time, so a message that grows a raw pointer or a std::map fails to
// COMPILE, naming the field — not at runtime on the other end of an ssh link.
//
// `fingerprint<T>()` is a consteval FNV-1a over the type's full shape: every
// struct name, field name, field type and variant order. Two binaries talk
// only if their fingerprints match, so a protocol change can never be
// misread as valid data; it's refused at the handshake.

#include <array>
#include <bit>
#include <concepts>
#include <cstdint>
#include <cstring>
#include <expected>
#include <meta>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace zero::wire {

// ── shape classification ──────────────────────────────────────────────────

template <class T> inline constexpr bool is_vector_v = false;
template <class T, class A> inline constexpr bool is_vector_v<std::vector<T, A>> = true;
template <class T> inline constexpr bool is_optional_v = false;
template <class T> inline constexpr bool is_optional_v<std::optional<T>> = true;
template <class T> inline constexpr bool is_variant_v = false;
template <class... T> inline constexpr bool is_variant_v<std::variant<T...>> = true;

template <class T>
concept Scalar = (std::integral<T> || std::is_enum_v<T>) && !std::same_as<T, bool>;

namespace detail {
consteval auto members_of(std::meta::info t) {
    return std::meta::nonstatic_data_members_of(t, std::meta::access_context::unchecked());
}
}  // namespace detail

/// Does T have an encoding? (recursive; see the table at the top)
template <class T>
consteval bool encodable() {
    using U = std::remove_cv_t<T>;
    if constexpr (std::same_as<U, bool> || Scalar<U> || std::same_as<U, std::string>) {
        return true;
    } else if constexpr (is_vector_v<U> || is_optional_v<U>) {
        return encodable<typename U::value_type>();
    } else if constexpr (is_variant_v<U>) {
        return []<class... A>(std::type_identity<std::variant<A...>>) {
            return sizeof...(A) <= 255 && (encodable<A>() && ...);
        }(std::type_identity<U>{});
    } else if constexpr (std::is_class_v<U> && std::is_aggregate_v<U>) {
        bool ok = true;
        template for (constexpr auto m : std::define_static_array(detail::members_of(^^U))) {
            ok = ok && encodable<typename[:std::meta::type_of(m):]>();
        }
        return ok;
    } else {
        return false;
    }
}

template <class T>
concept Wire = encodable<T>();

/// The fewest bytes a T takes on the wire. A vector of n of them needs at
/// least n times this many bytes left, so a count that couldn't possibly fit
/// is refused before anything is allocated.
template <class T>
consteval std::size_t min_encoded() {
    using U = std::remove_cv_t<T>;
    if constexpr (std::same_as<U, bool>) {
        return 1;
    } else if constexpr (Scalar<U>) {
        return sizeof(U);
    } else if constexpr (std::same_as<U, std::string> || is_vector_v<U>) {
        return 4;
    } else if constexpr (is_optional_v<U>) {
        return 1;
    } else if constexpr (is_variant_v<U>) {
        return 1;  // (the index, then at least what the smallest alternative takes: 1 is a safe floor)
    } else {
        std::size_t n = 0;
        template for (constexpr auto m : std::define_static_array(detail::members_of(^^U))) {
            n += min_encoded<typename[:std::meta::type_of(m):]>();
        }
        return n;
    }
}

// ── fingerprint ───────────────────────────────────────────────────────────

namespace detail {
consteval std::uint64_t mix(std::uint64_t h, std::string_view s) {
    for (const char c : s) h = (h ^ static_cast<unsigned char>(c)) * 0x100000001b3ull;
    return (h ^ 0xffu) * 0x100000001b3ull;  // terminator: "ab"+"c" != "a"+"bc"
}

template <class T>
consteval std::uint64_t shape(std::uint64_t h) {
    using U = std::remove_cv_t<T>;
    if constexpr (std::same_as<U, bool>) {
        return mix(h, "bool");
    } else if constexpr (Scalar<U>) {
        h = mix(h, std::is_enum_v<U> ? "enum" : (std::is_signed_v<U> ? "i" : "u"));
        if constexpr (std::is_enum_v<U>) h = mix(h, std::meta::identifier_of(^^U));
        constexpr char width[] = {static_cast<char>('0' + sizeof(U)), 0};
        return mix(h, width);
    } else if constexpr (std::same_as<U, std::string>) {
        return mix(h, "str");
    } else if constexpr (is_vector_v<U>) {
        return shape<typename U::value_type>(mix(h, "vec"));
    } else if constexpr (is_optional_v<U>) {
        return shape<typename U::value_type>(mix(h, "opt"));
    } else if constexpr (is_variant_v<U>) {
        return []<class... A>(std::type_identity<std::variant<A...>>, std::uint64_t x) {
            x = mix(x, "var");
            ((x = shape<A>(x)), ...);
            return mix(x, "/var");
        }(std::type_identity<U>{}, h);
    } else {
        h = mix(h, std::meta::identifier_of(^^U));
        template for (constexpr auto m : std::define_static_array(members_of(^^U))) {
            h = mix(h, std::meta::identifier_of(m));
            h = shape<typename[:std::meta::type_of(m):]>(h);
        }
        return mix(h, "/struct");
    }
}
}  // namespace detail

template <Wire T>
consteval std::uint64_t fingerprint() {
    return detail::shape<T>(0xcbf29ce484222325ull);
}

// ── encoding ──────────────────────────────────────────────────────────────

template <Scalar T>
constexpr auto to_le(T v) noexcept {
    using R = std::conditional_t<std::is_enum_v<T>, std::underlying_type<T>, std::type_identity<T>>::type;
    auto r = static_cast<R>(v);
    if constexpr (std::endian::native == std::endian::big && sizeof(R) > 1) r = std::byteswap(r);
    return r;
}

template <Wire T>
void encode(std::string& out, const T& v);

namespace detail {
inline void put_len(std::string& out, std::size_t n) {
    const auto le = to_le(static_cast<std::uint32_t>(n));
    out.append(reinterpret_cast<const char*>(&le), sizeof le);
}
}  // namespace detail

template <Wire T>
void encode(std::string& out, const T& v) {
    using U = std::remove_cv_t<T>;
    if constexpr (std::same_as<U, bool>) {
        out.push_back(v ? 1 : 0);
    } else if constexpr (Scalar<U>) {
        const auto le = to_le(v);
        out.append(reinterpret_cast<const char*>(&le), sizeof le);
    } else if constexpr (std::same_as<U, std::string>) {
        detail::put_len(out, v.size());
        out.append(v);
    } else if constexpr (is_vector_v<U>) {
        detail::put_len(out, v.size());
        for (const auto& e : v) encode(out, e);
    } else if constexpr (is_optional_v<U>) {
        out.push_back(v ? 1 : 0);
        if (v) encode(out, *v);
    } else if constexpr (is_variant_v<U>) {
        out.push_back(static_cast<char>(v.index()));
        std::visit([&](const auto& alt) { encode(out, alt); }, v);
    } else {
        template for (constexpr auto m : std::define_static_array(detail::members_of(^^U))) {
            encode(out, v.[:m:]);
        }
    }
}

// ── decoding ──────────────────────────────────────────────────────────────

enum class DecodeError : std::uint8_t { truncated, bad_bool, bad_tag, too_large, trailing };

[[nodiscard]] constexpr std::string_view describe(DecodeError e) noexcept {
    // The names come from the enum itself: adding an error can't forget one.
    template for (constexpr auto en : std::define_static_array(std::meta::enumerators_of(^^DecodeError))) {
        if (e == [:en:]) return std::meta::identifier_of(en);
    }
    return "?";
}

class Reader {
public:
    explicit Reader(std::string_view bytes) noexcept : p_{bytes.data()}, end_{bytes.data() + bytes.size()} {}
    [[nodiscard]] std::size_t left() const noexcept { return static_cast<std::size_t>(end_ - p_); }
    [[nodiscard]] const char* take(std::size_t n) noexcept {
        if (left() < n) return nullptr;
        const char* r = p_;
        p_ += n;
        return r;
    }

private:
    const char* p_;
    const char* end_;
};

inline constexpr std::size_t kMaxLen = 64u << 20;  // no single string/vector beyond 64 MiB

template <Wire T>
[[nodiscard]] std::expected<void, DecodeError> decode(Reader& r, T& v);

namespace detail {
inline std::expected<std::uint32_t, DecodeError> get_len(Reader& r) {
    const char* p = r.take(4);
    if (!p) return std::unexpected(DecodeError::truncated);
    std::uint32_t n;
    std::memcpy(&n, p, 4);
    n = to_le(n);
    if (n > kMaxLen) return std::unexpected(DecodeError::too_large);
    return n;
}

template <class V, std::size_t I>
std::expected<void, DecodeError> decode_alt(Reader& r, V& v) {
    std::variant_alternative_t<I, V> alt{};
    if (auto e = decode(r, alt); !e) return e;
    v.template emplace<I>(std::move(alt));
    return {};
}

template <class V>
std::expected<void, DecodeError> decode_variant(Reader& r, V& v, std::size_t idx) {
    using Fn = std::expected<void, DecodeError> (*)(Reader&, V&);
    static constexpr auto table = []<std::size_t... I>(std::index_sequence<I...>) {
        return std::array<Fn, sizeof...(I)>{&decode_alt<V, I>...};
    }(std::make_index_sequence<std::variant_size_v<V>>{});
    if (idx >= table.size()) return std::unexpected(DecodeError::bad_tag);
    return table[idx](r, v);
}
}  // namespace detail

template <Wire T>
std::expected<void, DecodeError> decode(Reader& r, T& v) {
    using U = std::remove_cv_t<T>;
    if constexpr (std::same_as<U, bool>) {
        const char* p = r.take(1);
        if (!p) return std::unexpected(DecodeError::truncated);
        if (*p != 0 && *p != 1) return std::unexpected(DecodeError::bad_bool);
        v = *p == 1;
    } else if constexpr (Scalar<U>) {
        decltype(to_le(v)) raw;
        const char* p = r.take(sizeof raw);
        if (!p) return std::unexpected(DecodeError::truncated);
        std::memcpy(&raw, p, sizeof raw);
        v = static_cast<U>(to_le(raw));  // to_le is its own inverse
    } else if constexpr (std::same_as<U, std::string>) {
        auto n = detail::get_len(r);
        if (!n) return std::unexpected(n.error());
        const char* p = r.take(*n);
        if (!p) return std::unexpected(DecodeError::truncated);
        v.assign(p, *n);
    } else if constexpr (is_vector_v<U>) {
        auto n = detail::get_len(r);
        if (!n) return std::unexpected(n.error());
        if (*n > r.left()) return std::unexpected(DecodeError::truncated);  // every element is >= 1 byte
        constexpr std::size_t kMin = min_encoded<typename U::value_type>() > 0 ? min_encoded<typename U::value_type>() : 1;
        if (static_cast<std::size_t>(*n) > r.left() / kMin) return std::unexpected(DecodeError::truncated);
        // (grown as elements are read, never sized up front: what's held is
        // what actually arrived)
        v.clear();
        v.reserve(std::min<std::size_t>(*n, 1024));
        for (std::uint32_t i = 0; i < *n; ++i) {
            auto& e = v.emplace_back();
            if (auto ok = decode(r, e); !ok) return ok;
        }
    } else if constexpr (is_optional_v<U>) {
        bool has = false;
        if (auto ok = decode(r, has); !ok) return ok;
        if (!has) { v.reset(); return {}; }
        v.emplace();
        return decode(r, *v);
    } else if constexpr (is_variant_v<U>) {
        const char* p = r.take(1);
        if (!p) return std::unexpected(DecodeError::truncated);
        return detail::decode_variant(r, v, static_cast<unsigned char>(*p));
    } else {
        template for (constexpr auto m : std::define_static_array(detail::members_of(^^U))) {
            if (auto ok = decode(r, v.[:m:]); !ok) return ok;
        }
    }
    return {};
}

// ── framing ───────────────────────────────────────────────────────────────
// A frame is u32 payload length + payload. One frame is one message.

inline constexpr std::size_t kMaxFrame = 80u << 20;

template <Wire T>
void append_frame(std::string& out, const T& msg) {
    const std::size_t at = out.size();
    out.append(4, '\0');
    encode(out, msg);
    const auto le = to_le(static_cast<std::uint32_t>(out.size() - at - 4));
    std::memcpy(out.data() + at, &le, 4);
}

/// Incremental frame splitter for a byte stream: feed() whatever read()
/// returned, then next() until it yields nothing.
template <Wire T>
class FrameReader {
public:
    void feed(std::string_view bytes) { buf_.append(bytes); }

    /// The next complete message; nullopt when more bytes are needed; an
    /// error when the stream is corrupt (the connection should be dropped).
    [[nodiscard]] std::expected<std::optional<T>, DecodeError> next() {
        if (buf_.size() - off_ < 4) return compact(), std::optional<T>{};
        std::uint32_t n;
        std::memcpy(&n, buf_.data() + off_, 4);
        n = to_le(n);
        if (n > kMaxFrame) return std::unexpected(DecodeError::too_large);
        if (buf_.size() - off_ - 4 < n) return compact(), std::optional<T>{};
        Reader r{std::string_view{buf_}.substr(off_ + 4, n)};
        off_ += 4 + n;
        T msg{};
        if (auto ok = decode(r, msg); !ok) return std::unexpected(ok.error());
        if (r.left() != 0) return std::unexpected(DecodeError::trailing);
        return std::optional<T>{std::move(msg)};
    }

private:
    void compact() {
        if (off_ == 0) return;
        buf_.erase(0, off_);
        off_ = 0;
    }
    std::string buf_;
    std::size_t off_ = 0;
};

}  // namespace zero::wire
