#include "zero/term/pictures.hpp"

#include "zero/term/png.hpp"

#include <toe/term/graphics.hpp>
#include <toe/term/screen.hpp>

#include <algorithm>
#include <cmath>
#include <set>
#include <string_view>

namespace zero::term {

namespace {

constexpr std::size_t kChunk = 4096;                // base64 bytes in one APC (kitty's own limit)
constexpr std::size_t kMaxRgba = 32u << 20;         // a picture bigger than this is never decoded or shown (it'd cost seconds on a slow link)
constexpr std::size_t kSentBudget = 128u << 20;     // pixels one terminal is asked to hold (kitty keeps about 320 MB; unplaced ones go first); as base64 it stays well under a client's 256 MiB of owed output
constexpr std::size_t kMaxPlaced = 64;              // placements a frame shows (the rest are unseen)

void base64_into(std::string& out, const std::uint8_t* d, std::size_t n) {
    static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::size_t i = 0;
    for (; i + 3 <= n; i += 3) {
        const std::uint32_t v = (std::uint32_t{d[i]} << 16) | (std::uint32_t{d[i + 1]} << 8) | d[i + 2];
        out += kTable[v >> 18];
        out += kTable[(v >> 12) & 63];
        out += kTable[(v >> 6) & 63];
        out += kTable[v & 63];
    }
    if (n - i == 1) {
        const std::uint32_t v = std::uint32_t{d[i]} << 16;
        out += kTable[v >> 18];
        out += kTable[(v >> 12) & 63];
        out += "==";
    } else if (n - i == 2) {
        const std::uint32_t v = (std::uint32_t{d[i]} << 16) | (std::uint32_t{d[i + 1]} << 8);
        out += kTable[v >> 18];
        out += kTable[(v >> 12) & 63];
        out += kTable[(v >> 6) & 63];
        out += '=';
    }
}

void apc(std::string& out, std::string_view keys, std::string_view payload = {}) {
    out += "\x1b_G";
    out += keys;
    if (!payload.empty()) {
        out += ';';
        out += payload;
    }
    out += "\x1b\\";
}

/// The pixels, as raw RGBA in chunks (q=1: the terminal says nothing unless it refused them).
void transmit(std::string& out, std::uint32_t id, const toe::term::Image& img) {
    std::string b;
    b.reserve((img.rgba.size() + 2) / 3 * 4);
    base64_into(b, img.rgba.data(), img.rgba.size());
    for (std::size_t at = 0; at < b.size(); at += kChunk) {
        const bool last = at + kChunk >= b.size();
        std::string keys;
        if (at == 0)
            keys = "a=t,f=32,s=" + std::to_string(img.width) + ",v=" + std::to_string(img.height) + ",i=" + std::to_string(id) + ",q=1,";
        keys += last ? "m=0" : "m=1";
        apc(out, keys, std::string_view(b).substr(at, kChunk));
    }
}

bool shows(const toe::term::Image* img) {
    return img && img->width > 0 && img->height > 0 &&
           img->rgba.size() == static_cast<std::size_t>(img->width) * static_cast<std::size_t>(img->height) * 4 && img->rgba.size() <= kMaxRgba;
}

/// The model's picture, cut to the frame and put in the terminal's terms:
/// the cell it starts in, px into it, the part of the image it shows.
bool place_of(const Pictures& p, const PictureBox& box, const toe::term::PictureDraw& d, const toe::term::Image& img, Pictures::Placed& out) {
    if (d.width <= 0 || d.height <= 0 || d.src_w <= 0 || d.src_h <= 0) return false;
    const double cw = p.cell_w, ch = p.cell_h;
    const double dx = (d.col - box.left) * cw + d.x, dy = (d.row - box.top) * ch + d.y;
    const double x0 = std::max(dx, 0.), y0 = std::max(dy, 0.);
    const double x1 = std::min(dx + d.width, box.w * cw), y1 = std::min(dy + d.height, box.h * ch);
    if (x1 - x0 < 1 || y1 - y0 < 1) return false;
    const double kx = d.src_w / d.width, ky = d.src_h / d.height;
    const double sx = d.src_x + (x0 - dx) * kx, sy = d.src_y + (y0 - dy) * ky;
    const double sw = (x1 - x0) * kx, sh = (y1 - y0) * ky;
    const int ix = static_cast<int>(x0), iy = static_cast<int>(y0);
    out.col = box.x + ix / p.cell_w;
    out.x = ix % p.cell_w;
    out.row = box.y + iy / p.cell_h;
    out.y = iy % p.cell_h;
    out.sx = std::clamp(static_cast<int>(std::lround(sx)), 0, img.width - 1);
    out.sy = std::clamp(static_cast<int>(std::lround(sy)), 0, img.height - 1);
    out.sw = std::clamp(static_cast<int>(std::lround(sw)), 1, img.width - out.sx);
    out.sh = std::clamp(static_cast<int>(std::lround(sh)), 1, img.height - out.sy);
    // Without c and r the terminal shows the part at its own pixels. Scaled
    // (a picture fitted to cells): stretched over the cells it covers.
    const bool native = std::abs((x1 - x0) - out.sw) <= 1.0 && std::abs((y1 - y0) - out.sh) <= 1.0;
    out.c = native ? 0 : std::max(1, static_cast<int>(std::lround((x1 - x0) / cw)));
    out.r = native ? 0 : std::max(1, static_cast<int>(std::lround((y1 - y0) / ch)));
    // (rounded up, it must not run past the frame's edge, onto its border)
    while (out.c > 1 && ix + out.c * p.cell_w > box.w * p.cell_w) --out.c;
    while (out.r > 1 && iy + out.r * p.cell_h > box.h * p.cell_h) --out.r;
    out.z = d.z;
    return true;
}

void put(std::string& out, const Pictures::Placed& n) {
    out += "\x1b[" + std::to_string(n.row + 1) + ';' + std::to_string(n.col + 1) + 'H';
    std::string k = "a=p,i=" + std::to_string(n.image) + ",p=" + std::to_string(n.place) + ",x=" + std::to_string(n.sx) +
                    ",y=" + std::to_string(n.sy) + ",w=" + std::to_string(n.sw) + ",h=" + std::to_string(n.sh);
    if (n.x) k += ",X=" + std::to_string(n.x);
    if (n.y) k += ",Y=" + std::to_string(n.y);
    if (n.c) k += ",c=" + std::to_string(n.c) + ",r=" + std::to_string(n.r);
    if (n.z) k += ",z=" + std::to_string(n.z);
    k += ",C=1,q=1";  // (the cursor stays; an answer only if it refuses)
    apc(out, k);
}

void erase(std::string& out, const Pictures::Placed& o) {
    apc(out, "a=d,d=i,i=" + std::to_string(o.image) + ",p=" + std::to_string(o.place) + ",q=2");
}

/// Over what a terminal is asked to hold: the images no frame shows go, the
/// oldest first (ids rise), until it's under.
std::string evict_unplaced(Pictures& p) {
    std::set<std::uint32_t> shown;
    for (const auto& [_, list] : p.placed)
        for (const auto& pl : list) shown.insert(pl.image);
    std::vector<std::map<Pictures::Image, Pictures::Sent>::iterator> idle;
    for (auto it = p.sent.begin(); it != p.sent.end(); ++it)
        if (!shown.contains(it->second.id)) idle.push_back(it);
    std::ranges::sort(idle, {}, [](const auto& it) { return it->second.id; });
    std::string out;
    for (const auto& it : idle) {
        if (p.sent_bytes <= kSentBudget) break;
        apc(out, "a=d,d=I,i=" + std::to_string(it->second.id) + ",q=2");
        p.sent_bytes -= it->second.bytes;
        p.sent.erase(it);
    }
    return out;
}

}  // namespace

void install_image_decoders() {
    toe::term::set_png_decoder([](const std::uint8_t* d, std::size_t n, int& w, int& h, std::vector<std::uint8_t>& rgba) {
        return decode_png(d, n, w, h, rgba, kMaxRgba / 4);
    });
    toe::term::set_zlib_inflater([](const std::uint8_t* d, std::size_t n, std::vector<std::uint8_t>& out) { return inflate_zlib(d, n, out, kMaxRgba); });
    toe::term::set_graphics_media_allowed(false);
}

std::string sync_pictures(Pictures& p, const toe::term::Model& m, const PictureBox& box) {
    if (!p.kitty || p.cell_w <= 0 || p.cell_h <= 0) return {};
    const auto& g = m.screen.graphics();
    std::vector<toe::term::PictureDraw> draws;
    if (!g.empty() && box.w > 0 && box.h > 0) draws = m.screen.picture_draws();  // (out of view: none)
    auto& old = p.placed[box.frame];
    if (draws.empty() && old.empty()) {
        p.placed.erase(box.frame);
        return {};
    }
    std::string out;
    const bool alt = m.screen.on_alt_screen();
    std::vector<Pictures::Placed> now;
    for (const auto& d : draws) {
        if (now.size() >= kMaxPlaced) break;
        const toe::term::Image* img = g.image_by_key(d.image);
        if (!shows(img)) continue;
        Pictures::Placed pl;
        if (!place_of(p, box, d, *img, pl)) continue;
        auto& sent = p.sent[{box.buffer, alt, d.image}];
        if (sent.id == 0) sent.id = p.next_image++;
        if (sent.version != img->version + 1) {  // (0: never sent)
            if (sent.version != 0)               // new pixels under the same id: the terminal drops its placements of it
                for (auto& [_, list] : p.placed) std::erase_if(list, [&](const Pictures::Placed& o) { return o.image == sent.id; });
            transmit(out, sent.id, *img);
            sent.version = img->version + 1;
            p.sent_bytes = p.sent_bytes - sent.bytes + img->rgba.size();
            sent.bytes = img->rgba.size();
        }
        pl.image = sent.id;
        now.push_back(pl);
    }
    // keep a placement that is still just as it was; the rest change
    auto& before = p.placed[box.frame];  // (the transmit above may have trimmed it)
    std::vector<bool> kept(before.size(), false);
    for (auto& n : now)
        for (std::size_t i = 0; i < before.size(); ++i)
            if (!kept[i] && before[i].same(n)) {
                kept[i] = true;
                n.place = before[i].place;
                break;
            }
    for (std::size_t i = 0; i < before.size(); ++i)
        if (!kept[i]) erase(out, before[i]);
    for (auto& n : now)
        if (n.place == 0) {
            n.place = p.next_place++;
            if (p.next_place == 0) p.next_place = 1;
            put(out, n);
        }
    if (now.empty()) p.placed.erase(box.frame);
    else before = std::move(now);
    if (p.sent_bytes > kSentBudget) out += evict_unplaced(p);
    return out;
}

std::string clear_pictures(Pictures& p) {
    const bool any = std::ranges::any_of(p.placed, [](const auto& kv) { return !kv.second.empty(); });
    p.placed.clear();
    if (!any) return {};
    std::string out;
    apc(out, "a=d,d=a,q=2");
    return out;
}

std::string prune_pictures(Pictures& p, const toe::term::Model& m, std::uint32_t buffer) {
    std::string out;
    const bool alt = m.screen.on_alt_screen();
    const auto& g = m.screen.graphics();
    for (auto it = p.sent.begin(); it != p.sent.end();) {
        // (the alternate screen's pictures end with it: a program leaving it takes its images along)
        const bool dead = it->first.alt == alt ? !g.image_by_key(it->first.key) : (it->first.alt && !alt);
        if (it->first.buffer == buffer && dead) {
            apc(out, "a=d,d=I,i=" + std::to_string(it->second.id) + ",q=2");
            p.sent_bytes -= it->second.bytes;
            it = p.sent.erase(it);
        } else {
            ++it;
        }
    }
    return out;
}

bool refuse_picture(Pictures& p, std::uint32_t id) {
    const auto it = std::ranges::find_if(p.sent, [&](const auto& kv) { return kv.second.id == id; });
    if (it == p.sent.end()) return false;  // (an answer to what was already replaced or freed)
    constexpr int kRetries = 2;
    if (++p.refused[it->first] > kRetries) return false;
    for (auto& [_, list] : p.placed) std::erase_if(list, [&](const Pictures::Placed& o) { return o.image == id; });
    p.sent_bytes -= it->second.bytes;
    p.sent.erase(it);
    return true;
}

std::string drop_pictures(Pictures& p, std::uint32_t buffer) {
    std::string out;
    for (auto it = p.sent.begin(); it != p.sent.end();) {
        if (it->first.buffer == buffer) {
            apc(out, "a=d,d=I,i=" + std::to_string(it->second.id) + ",q=2");
            p.sent_bytes -= it->second.bytes;
            it = p.sent.erase(it);
        } else {
            ++it;
        }
    }
    return out;
}

}  // namespace zero::term
