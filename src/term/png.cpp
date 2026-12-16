#include "zero/term/png.hpp"

#include <array>
#include <cstring>

namespace zero::term {

namespace {

// ── deflate ────────────────────────────────────────────────────────────────

/// LSB-first bit reader. After any get() fewer than 8 bits are buffered, so
/// byte alignment is just dropping the buffer.
struct Bits {
    const std::uint8_t* p;
    std::size_t len;
    std::size_t pos = 0;
    std::uint32_t buf = 0;
    int cnt = 0;

    bool get(int n, std::uint32_t& v) {
        while (cnt < n) {
            if (pos >= len) return false;
            buf |= static_cast<std::uint32_t>(p[pos++]) << cnt;
            cnt += 8;
        }
        v = buf & ((1u << n) - 1u);
        buf >>= n;
        cnt -= n;
        return true;
    }
    void align() {
        buf = 0;
        cnt = 0;
    }
};

/// A canonical Huffman code: how many codes of each length, and the symbols
/// in code order.
struct Huff {
    std::uint16_t count[16];
    std::uint16_t sym[288];
};

/// Build from code lengths. False when over-subscribed, or incomplete (but a
/// lone 1-bit code, or no codes at all, is allowed).
bool build(const std::uint8_t* lens, int n, Huff& h) {
    std::memset(&h, 0, sizeof h);
    for (int i = 0; i < n; ++i) ++h.count[lens[i]];
    int used = n - h.count[0];
    int left = 1;
    for (int l = 1; l < 16; ++l) {
        left <<= 1;
        left -= h.count[l];
        if (left < 0) return false;
    }
    if (left > 0 && used > 0 && !(used == 1 && h.count[1] == 1)) return false;
    std::uint16_t offs[16];
    offs[1] = 0;
    for (int l = 1; l < 15; ++l) offs[l + 1] = static_cast<std::uint16_t>(offs[l] + h.count[l]);
    for (int i = 0; i < n; ++i)
        if (lens[i] != 0) h.sym[offs[lens[i]]++] = static_cast<std::uint16_t>(i);
    return true;
}

bool decode(Bits& b, const Huff& h, int& out) {
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16; ++l) {
        std::uint32_t bit = 0;
        if (!b.get(1, bit)) return false;
        code |= static_cast<int>(bit);
        int count = h.count[l];
        if (code - count < first) {
            out = h.sym[index + (code - first)];
            return true;
        }
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return false;
}

constexpr std::uint16_t kLenBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                        31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr std::uint8_t kLenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                        2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr std::uint16_t kDistBase[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,
                                         33,  49,  65,  97,  129, 193,  257,  385,  513,  769,
                                         1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr std::uint8_t kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                         6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

/// Copy a match of `len` bytes from `dist` back.
bool copy_match(std::vector<std::uint8_t>& out, std::size_t max_out, std::size_t dist, std::size_t len) {
    if (dist > out.size() || len > max_out - out.size()) return false;
    std::size_t old = out.size();
    out.resize(old + len);
    for (std::size_t i = 0; i < len; ++i) out[old + i] = out[old - dist + i];
    return true;
}

/// One match: the length symbol is already read.
bool match(Bits& b, const Huff& dist, int lsym, std::vector<std::uint8_t>& out, std::size_t max_out) {
    lsym -= 257;
    if (lsym < 0 || lsym >= 29) return false;
    std::uint32_t extra = 0;
    if (!b.get(kLenExtra[lsym], extra)) return false;
    std::size_t len = kLenBase[lsym] + extra;
    int dsym = 0;
    if (!decode(b, dist, dsym) || dsym >= 30) return false;
    if (!b.get(kDistExtra[dsym], extra)) return false;
    return copy_match(out, max_out, kDistBase[dsym] + extra, len);
}

bool codes(Bits& b, const Huff& lit, const Huff& dist, std::vector<std::uint8_t>& out, std::size_t max_out) {
    for (;;) {
        int sym = 0;
        if (!decode(b, lit, sym)) return false;
        if (sym < 256) {
            if (out.size() >= max_out) return false;
            out.push_back(static_cast<std::uint8_t>(sym));
        } else if (sym == 256) {
            return true;
        } else if (!match(b, dist, sym, out, max_out)) {
            return false;
        }
    }
}

bool stored(Bits& b, std::vector<std::uint8_t>& out, std::size_t max_out) {
    b.align();
    if (b.len - b.pos < 4) return false;
    const std::uint8_t* q = b.p + b.pos;
    unsigned n = q[0] | (q[1] << 8);
    unsigned nn = q[2] | (q[3] << 8);
    b.pos += 4;
    if ((n ^ 0xffffu) != nn) return false;
    if (b.len - b.pos < n || n > max_out - out.size()) return false;
    out.insert(out.end(), b.p + b.pos, b.p + b.pos + n);
    b.pos += n;
    return true;
}

bool fixed(Bits& b, std::vector<std::uint8_t>& out, std::size_t max_out) {
    std::uint8_t lens[288];
    for (int i = 0; i < 288; ++i) lens[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
    std::uint8_t dl[32];
    std::memset(dl, 5, sizeof dl);
    Huff lit, dist;
    if (!build(lens, 288, lit) || !build(dl, 32, dist)) return false;
    return codes(b, lit, dist, out, max_out);
}

/// Read `total` code lengths with the code-length code `cl`.
bool read_lengths(Bits& b, const Huff& cl, std::uint8_t* lens, int total) {
    int i = 0;
    while (i < total) {
        int sym = 0;
        if (!decode(b, cl, sym)) return false;
        if (sym < 16) {
            lens[i++] = static_cast<std::uint8_t>(sym);
            continue;
        }
        std::uint32_t r = 0;
        std::uint8_t val = 0;
        int rep = 0;
        if (sym == 16) {
            if (i == 0 || !b.get(2, r)) return false;
            val = lens[i - 1];
            rep = 3 + static_cast<int>(r);
        } else if (sym == 17) {
            if (!b.get(3, r)) return false;
            rep = 3 + static_cast<int>(r);
        } else {
            if (!b.get(7, r)) return false;
            rep = 11 + static_cast<int>(r);
        }
        if (rep > total - i) return false;
        while (rep-- > 0) lens[i++] = val;
    }
    return true;
}

bool dynamic(Bits& b, std::vector<std::uint8_t>& out, std::size_t max_out) {
    static constexpr std::uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    std::uint32_t hlit = 0, hdist = 0, hclen = 0;
    if (!b.get(5, hlit) || !b.get(5, hdist) || !b.get(4, hclen)) return false;
    int nlen = static_cast<int>(hlit) + 257, ndist = static_cast<int>(hdist) + 1;
    if (nlen > 286 || ndist > 30) return false;
    std::uint8_t cl_lens[19] = {};
    for (std::uint32_t i = 0; i < hclen + 4; ++i) {
        std::uint32_t v = 0;
        if (!b.get(3, v)) return false;
        cl_lens[order[i]] = static_cast<std::uint8_t>(v);
    }
    Huff cl;
    if (!build(cl_lens, 19, cl)) return false;
    std::uint8_t lens[286 + 30] = {};
    if (!read_lengths(b, cl, lens, nlen + ndist)) return false;
    if (lens[256] == 0) return false;
    Huff lit, dist;
    if (!build(lens, nlen, lit) || !build(lens + nlen, ndist, dist)) return false;
    return codes(b, lit, dist, out, max_out);
}

bool inflate_raw(Bits& b, std::vector<std::uint8_t>& out, std::size_t max_out) {
    for (bool last = false; !last;) {
        std::uint32_t fin = 0, type = 0;
        if (!b.get(1, fin) || !b.get(2, type)) return false;
        last = fin != 0;
        bool ok = false;
        if (type == 0) ok = stored(b, out, max_out);
        else if (type == 1) ok = fixed(b, out, max_out);
        else if (type == 2) ok = dynamic(b, out, max_out);
        if (!ok) return false;
    }
    return true;
}

std::uint32_t adler32(const std::uint8_t* p, std::size_t n) {
    std::uint32_t a = 1, b = 0;
    while (n > 0) {
        std::size_t k = n < 5552 ? n : 5552;
        for (std::size_t i = 0; i < k; ++i) {
            a += p[i];
            b += a;
        }
        a %= 65521u;
        b %= 65521u;
        p += k;
        n -= k;
    }
    return (b << 16) | a;
}

// ── PNG ────────────────────────────────────────────────────────────────────

constexpr std::array<std::uint32_t, 256> make_crc_table() {
    std::array<std::uint32_t, 256> t{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c & 1u) ? 0xedb88320u ^ (c >> 1) : c >> 1;
        t[i] = c;
    }
    return t;
}
constexpr std::array<std::uint32_t, 256> kCrc = make_crc_table();

std::uint32_t crc32(const std::uint8_t* p, std::size_t n) {
    std::uint32_t c = 0xffffffffu;
    for (std::size_t i = 0; i < n; ++i) c = kCrc[(c ^ p[i]) & 0xffu] ^ (c >> 8);
    return c ^ 0xffffffffu;
}

std::uint32_t be32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) | p[3];
}

constexpr std::uint64_t kMaxPixels = 64ull << 20;
constexpr std::uint32_t kMaxSide = 16384;

struct Header {
    int w = 0, h = 0;
    int depth = 0, ctype = 0;
    bool interlaced = false;
    int channels = 1;
};

struct Pass {
    int x0, y0, dx, dy;
    int pw, ph;
};

struct Meta {
    Header hdr;
    std::uint64_t max_pixels = ~std::uint64_t{0};
    std::vector<std::uint8_t> idat;
    std::uint8_t pal[256 * 3] = {};
    int npal = 0;
    std::vector<std::uint8_t> trns;
    bool have_ihdr = false, have_plte = false, have_idat = false, idat_done = false, have_iend = false;
};

int channels_of(int ctype) {
    switch (ctype) {
        case 0: return 1;
        case 2: return 3;
        case 3: return 1;
        case 4: return 2;
        default: return 4;
    }
}

bool depth_ok(int ctype, int depth) {
    switch (ctype) {
        case 0: return depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16;
        case 3: return depth == 1 || depth == 2 || depth == 4 || depth == 8;
        case 2:
        case 4:
        case 6: return depth == 8 || depth == 16;
        default: return false;
    }
}

bool parse_ihdr(const std::uint8_t* d, std::size_t n, Header& h, std::uint64_t max_pixels) {
    if (n != 13) return false;
    std::uint32_t w = be32(d), ht = be32(d + 4);
    if (w < 1 || ht < 1 || w > kMaxSide || ht > kMaxSide) return false;
    if (static_cast<std::uint64_t>(w) * ht > std::min(max_pixels, kMaxPixels)) return false;
    h.w = static_cast<int>(w);
    h.h = static_cast<int>(ht);
    h.depth = d[8];
    h.ctype = d[9];
    if (!depth_ok(h.ctype, h.depth)) return false;
    if (d[10] != 0 || d[11] != 0 || d[12] > 1) return false;
    h.interlaced = d[12] == 1;
    h.channels = channels_of(h.ctype);
    return true;
}

bool parse_plte(const std::uint8_t* d, std::size_t n, Meta& m) {
    if (m.have_plte || m.have_idat || m.hdr.ctype == 0 || m.hdr.ctype == 4) return false;
    if (n == 0 || n % 3 != 0 || n > 256 * 3) return false;
    std::memcpy(m.pal, d, n);
    m.npal = static_cast<int>(n / 3);
    m.have_plte = true;
    return true;
}

bool parse_trns(const std::uint8_t* d, std::size_t n, Meta& m) {
    if (m.have_idat || !m.trns.empty()) return false;
    int ct = m.hdr.ctype;
    if (ct == 4 || ct == 6) return false;
    if ((ct == 0 && n != 2) || (ct == 2 && n != 6) || (ct == 3 && (n == 0 || n > 256))) return false;
    m.trns.assign(d, d + n);
    return true;
}

/// One chunk, its CRC already verified. Sets `done` at IEND.
bool take_chunk(const std::uint8_t* type, const std::uint8_t* d, std::size_t n, Meta& m) {
    auto is = [&](const char* s) { return std::memcmp(type, s, 4) == 0; };
    if (!m.have_ihdr) {
        if (!is("IHDR") || !parse_ihdr(d, n, m.hdr, m.max_pixels)) return false;
        m.have_ihdr = true;
        return true;
    }
    if (is("IDAT")) {
        if (m.idat_done) return false;
        m.have_idat = true;
        m.idat.insert(m.idat.end(), d, d + n);
        return true;
    }
    if (m.have_idat) m.idat_done = true;
    if (is("IEND")) {
        m.have_iend = true;
        return n == 0;
    }
    if (is("IHDR")) return false;
    if (is("PLTE")) return parse_plte(d, n, m);
    if (is("tRNS")) return parse_trns(d, n, m);
    return (type[0] & 0x20) != 0;  // unknown: ancillary is skipped, critical refused
}

bool read_chunks(const std::uint8_t* data, std::size_t len, Meta& m) {
    static constexpr std::uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    if (len < 8 || std::memcmp(data, sig, 8) != 0) return false;
    std::size_t pos = 8;
    while (!m.have_iend) {
        if (len - pos < 12) return false;
        std::uint32_t n = be32(data + pos);
        if (n > 0x7fffffffu || n > len - pos - 12) return false;
        const std::uint8_t* type = data + pos + 4;
        if (crc32(type, std::size_t{n} + 4) != be32(type + 4 + n)) return false;
        if (!take_chunk(type, type + 4, n, m)) return false;
        pos += std::size_t{n} + 12;
    }
    return m.have_idat;
}

std::uint64_t row_bytes(const Header& h, int pw) {
    return (static_cast<std::uint64_t>(pw) * h.channels * h.depth + 7) / 8;
}

/// The passes of the image: one, or Adam7's seven (some empty).
int make_passes(const Header& h, Pass* ps) {
    if (!h.interlaced) {
        ps[0] = {0, 0, 1, 1, h.w, h.h};
        return 1;
    }
    static constexpr int xo[7] = {0, 4, 0, 2, 0, 1, 0}, yo[7] = {0, 0, 4, 0, 2, 0, 1};
    static constexpr int xs[7] = {8, 8, 4, 4, 2, 2, 1}, ys[7] = {8, 8, 8, 4, 4, 2, 2};
    for (int i = 0; i < 7; ++i) {
        int pw = h.w > xo[i] ? (h.w - xo[i] + xs[i] - 1) / xs[i] : 0;
        int ph = h.h > yo[i] ? (h.h - yo[i] + ys[i] - 1) / ys[i] : 0;
        ps[i] = {xo[i], yo[i], xs[i], ys[i], pw, ph};
    }
    return 7;
}

/// Bytes the filtered data must have, in total.
std::uint64_t raw_size(const Header& h, const Pass* ps, int np) {
    std::uint64_t total = 0;
    for (int i = 0; i < np; ++i)
        if (ps[i].pw > 0 && ps[i].ph > 0) total += (1 + row_bytes(h, ps[i].pw)) * ps[i].ph;
    return total;
}

int paeth(int a, int b, int c) {
    int p = a + b - c;
    int pa = p > a ? p - a : a - p, pb = p > b ? p - b : b - p, pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc) return a;
    return pb <= pc ? b : c;
}

/// Undo one row's filter in place; `prev` is the row above, unfiltered.
bool unfilter_row(int ft, std::uint8_t* row, const std::uint8_t* prev, std::size_t n, std::size_t bpp) {
    switch (ft) {
        case 0: return true;
        case 1:
            for (std::size_t i = bpp; i < n; ++i) row[i] = static_cast<std::uint8_t>(row[i] + row[i - bpp]);
            return true;
        case 2:
            for (std::size_t i = 0; i < n; ++i) row[i] = static_cast<std::uint8_t>(row[i] + prev[i]);
            return true;
        case 3:
            for (std::size_t i = 0; i < n; ++i) {
                int left = i >= bpp ? row[i - bpp] : 0;
                row[i] = static_cast<std::uint8_t>(row[i] + ((left + prev[i]) >> 1));
            }
            return true;
        case 4:
            for (std::size_t i = 0; i < n; ++i) {
                int left = i >= bpp ? row[i - bpp] : 0;
                int ul = i >= bpp ? prev[i - bpp] : 0;
                row[i] = static_cast<std::uint8_t>(row[i] + paeth(left, prev[i], ul));
            }
            return true;
        default: return false;
    }
}

/// Unfilter every row of every pass, in place. `raw` is exactly raw_size long.
bool unfilter(const Header& h, const Pass* ps, int np, std::vector<std::uint8_t>& raw) {
    std::size_t bpp = static_cast<std::size_t>((h.channels * h.depth + 7) / 8);
    std::size_t pos = 0;
    std::vector<std::uint8_t> zeros;
    for (int i = 0; i < np; ++i) {
        if (ps[i].pw <= 0 || ps[i].ph <= 0) continue;
        std::size_t rb = static_cast<std::size_t>(row_bytes(h, ps[i].pw));
        zeros.assign(rb, 0);
        const std::uint8_t* prev = zeros.data();
        for (int y = 0; y < ps[i].ph; ++y) {
            std::uint8_t* row = raw.data() + pos + 1;
            if (!unfilter_row(raw[pos], row, prev, rb, bpp)) return false;
            prev = row;
            pos += rb + 1;
        }
    }
    return true;
}

/// Sample `i` of a row, at its full depth.
unsigned sample(const std::uint8_t* row, std::size_t i, int depth) {
    if (depth == 8) return row[i];
    if (depth == 16) return (static_cast<unsigned>(row[2 * i]) << 8) | row[2 * i + 1];
    std::size_t bit = i * static_cast<std::size_t>(depth);
    unsigned shift = static_cast<unsigned>(8 - depth - static_cast<int>(bit & 7));
    return (row[bit >> 3] >> shift) & ((1u << depth) - 1u);
}

std::uint8_t to8(unsigned v, int depth) {
    if (depth == 8) return static_cast<std::uint8_t>(v);
    if (depth == 16) return static_cast<std::uint8_t>(v >> 8);
    return static_cast<std::uint8_t>(v * 255u / ((1u << depth) - 1u));
}

unsigned trns_word(const Meta& m, int i) { return (static_cast<unsigned>(m.trns[2 * i]) << 8) | m.trns[2 * i + 1]; }

/// Pixel x of an unfiltered row to RGBA. False on a palette index past PLTE.
bool pixel(const Meta& m, const std::uint8_t* row, int x, std::uint8_t* px) {
    const Header& h = m.hdr;
    std::size_t base = static_cast<std::size_t>(x) * h.channels;
    unsigned s0 = sample(row, base, h.depth);
    switch (h.ctype) {
        case 0: {
            px[0] = px[1] = px[2] = to8(s0, h.depth);
            px[3] = (!m.trns.empty() && s0 == trns_word(m, 0)) ? 0 : 255;
            return true;
        }
        case 2: {
            unsigned s1 = sample(row, base + 1, h.depth), s2 = sample(row, base + 2, h.depth);
            px[0] = to8(s0, h.depth);
            px[1] = to8(s1, h.depth);
            px[2] = to8(s2, h.depth);
            bool key = !m.trns.empty() && s0 == trns_word(m, 0) && s1 == trns_word(m, 1) && s2 == trns_word(m, 2);
            px[3] = key ? 0 : 255;
            return true;
        }
        case 3: {
            if (static_cast<int>(s0) >= m.npal) return false;
            std::memcpy(px, m.pal + 3 * s0, 3);
            px[3] = s0 < m.trns.size() ? m.trns[s0] : 255;
            return true;
        }
        case 4:
            px[0] = px[1] = px[2] = to8(s0, h.depth);
            px[3] = to8(sample(row, base + 1, h.depth), h.depth);
            return true;
        default:
            px[0] = to8(s0, h.depth);
            px[1] = to8(sample(row, base + 1, h.depth), h.depth);
            px[2] = to8(sample(row, base + 2, h.depth), h.depth);
            px[3] = to8(sample(row, base + 3, h.depth), h.depth);
            return true;
    }
}

/// Scatter the unfiltered passes into the RGBA image.
bool emit(const Meta& m, const Pass* ps, int np, const std::vector<std::uint8_t>& raw, std::vector<std::uint8_t>& rgba) {
    const Header& h = m.hdr;
    std::size_t pos = 0;
    for (int i = 0; i < np; ++i) {
        const Pass& p = ps[i];
        if (p.pw <= 0 || p.ph <= 0) continue;
        std::size_t rb = static_cast<std::size_t>(row_bytes(h, p.pw));
        for (int y = 0; y < p.ph; ++y) {
            const std::uint8_t* row = raw.data() + pos + 1;
            pos += rb + 1;
            std::size_t oy = static_cast<std::size_t>(p.y0 + y * p.dy) * static_cast<std::size_t>(h.w);
            for (int x = 0; x < p.pw; ++x) {
                std::size_t ox = oy + static_cast<std::size_t>(p.x0 + x * p.dx);
                if (!pixel(m, row, x, rgba.data() + ox * 4)) return false;
            }
        }
    }
    return true;
}

}  // namespace

bool inflate_zlib(const std::uint8_t* data, std::size_t len, std::vector<std::uint8_t>& out, std::size_t max_out) {
    out.clear();
    if (data == nullptr || len < 6) return false;
    unsigned cmf = data[0], flg = data[1];
    if ((cmf & 15u) != 8 || (cmf >> 4) > 7 || ((cmf << 8) | flg) % 31 != 0 || (flg & 0x20u) != 0) return false;
    Bits b{data + 2, len - 2};
    if (!inflate_raw(b, out, max_out)) return false;
    if (b.len - b.pos < 4) return false;
    return be32(b.p + b.pos) == adler32(out.data(), out.size());
}

bool decode_png(const std::uint8_t* data, std::size_t len, int& w, int& h, std::vector<std::uint8_t>& rgba, std::uint64_t max_pixels) {
    if (data == nullptr) return false;
    Meta m;
    m.max_pixels = max_pixels;
    if (!read_chunks(data, len, m)) return false;
    if (m.hdr.ctype == 3 && !m.have_plte) return false;
    if (m.hdr.ctype == 3 && m.trns.size() > static_cast<std::size_t>(m.npal)) return false;
    Pass ps[7];
    int np = make_passes(m.hdr, ps);
    std::uint64_t want = raw_size(m.hdr, ps, np);
    if (want > SIZE_MAX / 2) return false;
    std::vector<std::uint8_t> raw;
    if (!inflate_zlib(m.idat.data(), m.idat.size(), raw, static_cast<std::size_t>(want))) return false;
    if (raw.size() != want) return false;
    if (!unfilter(m.hdr, ps, np, raw)) return false;
    rgba.assign(static_cast<std::size_t>(m.hdr.w) * static_cast<std::size_t>(m.hdr.h) * 4, 0);
    if (!emit(m, ps, np, raw, rgba)) return false;
    w = m.hdr.w;
    h = m.hdr.h;
    return true;
}

}  // namespace zero::term
