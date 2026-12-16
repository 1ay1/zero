#pragma once
// A PNG decoder and a zlib inflater, with no dependencies. The bytes come
// from untrusted terminal programs (inline images), so both functions return
// false on any malformed input: they never throw, never read out of bounds,
// and cap what they allocate.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace zero::term {

/// Inflate an RFC 1950 zlib stream (header and Adler-32 checked) holding an
/// RFC 1951 deflate stream. False on malformed input, or when the output
/// would grow past max_out bytes. `out` is replaced.
bool inflate_zlib(const std::uint8_t* data, std::size_t len, std::vector<std::uint8_t>& out,
                  std::size_t max_out = 256u << 20);

/// Decode a PNG to tightly packed RGBA8, top-left origin. Colour types 0, 2,
/// 3, 4, 6 at their valid depths, PLTE + tRNS, every filter, Adam7. 16-bit
/// samples keep their high byte; no gamma. Every chunk's CRC is checked.
/// False on any problem, or a picture of more than `max_pixels` (the outputs
/// are then unspecified).
bool decode_png(const std::uint8_t* data, std::size_t len, int& w, int& h, std::vector<std::uint8_t>& rgba,
                std::uint64_t max_pixels = 64ull << 20);

}  // namespace zero::term
