// Pictures in a frame, as kitty graphics: what the model holds goes to the
// terminal once, where it lands, and only what changed after.

#include <cstdio>
#include <cstring>

#include <maya/terminal/replies.hpp>
#include "zero/term/png.hpp"
#include <toe/term/graphics.hpp>
#include <toe/term/update.hpp>

#include "zero/term/pictures.hpp"
#include "zt.hpp"

// (a failure says what it saw, not only what it expected)
#define EXPECT(cond, ...)                          \
    do {                                           \
        const bool ok_ = static_cast<bool>(cond);  \
        if (!ok_) {                                \
            std::fprintf(stderr, "    " __VA_ARGS__); \
            std::fputc('\n', stderr);              \
        }                                          \
        CHECK(ok_);                                \
    } while (0)

using namespace zero;
using toe::term::Model;

namespace {
Model make(int cols, int rows) {
    toe::term::Config cfg;
    cfg.scrollback_lines = 100;
    Model m{cfg, toe::Extent{cols, rows}};
    m.screen.set_cell_size(10, 20);
    return m;
}
void feed(Model& m, std::string_view s) { (void)toe::term::feed_output(m, s); }

term::Pictures terminal() {
    term::Pictures p;
    p.kitty = true;
    p.cell_w = 10;
    p.cell_h = 20;
    return p;
}

constexpr term::PictureBox kBox{1, 7, 5, 2, 40, 10, 0};  // frame 1 of buffer 7: at column 5, row 2, 40 x 10 cells

/// A 2x1 picture, over 3x2 cells, at the cursor.
const char* kPlace = "\x1b_Ga=T,f=24,s=2,v=1,i=9,c=3,r=2;/wAA/wAA\x1b\\";

std::string base64_decode(std::string_view s) {
    std::string out;
    std::uint32_t acc = 0;
    int bits = 0;
    for (const char c : s) {
        const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        const char* at = c == '=' ? nullptr : std::strchr(t, c);
        if (!at || !c) continue;
        acc = (acc << 6) | static_cast<std::uint32_t>(at - t);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += static_cast<char>((acc >> bits) & 255);
        }
    }
    return out;
}
}  // namespace

TEST("pictures: a placed picture is sent once, where it lands, and not again") {
    Model m = make(40, 10);
    feed(m, "\x1b[3;4H");  // row 3, column 4
    feed(m, kPlace);
    term::Pictures p = terminal();
    const std::string out = term::sync_pictures(p, m, kBox);
    EXPECT(out.find("a=t,f=32,s=2,v=1,i=") != std::string::npos, "the pixels weren't sent: %s", out.c_str());
    EXPECT(out.find("a=p,") != std::string::npos, "no placement");
    // frame at (5,2) + the picture's cell (col 3, row 2): column 9, row 5 (1-based: 9;... -> 6;9)
    EXPECT(out.find("\x1b[5;9H") != std::string::npos, "not where it lands: %s", out.c_str());
    EXPECT(out.find("C=1") != std::string::npos, "the cursor would move");
    EXPECT(term::sync_pictures(p, m, kBox).empty(), "nothing changed, yet something was sent");
}

TEST("pictures: the pixels that cross are the picture's") {
    Model m = make(40, 10);
    feed(m, kPlace);
    term::Pictures p = terminal();
    const std::string out = term::sync_pictures(p, m, kBox);
    // every chunk of the image's transmission, joined
    std::string b64;
    for (std::size_t i = out.find("\x1b_Ga=t"); i != std::string::npos; i = out.find("\x1b_G", i + 1)) {
        const auto semi = out.find(';', i), end = out.find("\x1b\\", i);
        if (semi == std::string::npos || end == std::string::npos || semi > end) break;
        if (out.compare(i, 8, "\x1b_Ga=p,i=") == 0) break;
        b64 += out.substr(semi + 1, end - semi - 1);
    }
    const std::string px = base64_decode(b64);
    EXPECT(px.size() == 8, "2x1 RGBA is 8 bytes, got %zu", px.size());
    if (px.size() == 8) {
        EXPECT(static_cast<unsigned char>(px[0]) == 255 && px[1] == 0 && px[2] == 0 && static_cast<unsigned char>(px[3]) == 255, "the first pixel isn't red");
        EXPECT(static_cast<unsigned char>(px[4]) == 255 && px[5] == 0 && px[6] == 0, "the second pixel isn't red");
    }
}

TEST("pictures: one the program deletes comes off; the same one placed again is sent as a placement only") {
    Model m = make(40, 10);
    feed(m, kPlace);
    term::Pictures p = terminal();
    (void)term::sync_pictures(p, m, kBox);
    feed(m, "\x1b_Ga=d,d=a\x1b\\");
    const std::string off = term::sync_pictures(p, m, kBox);
    EXPECT(off.find("a=d,d=i,i=") != std::string::npos, "the picture stayed: '%s'", off.c_str());
    EXPECT(off.find("a=p,") == std::string::npos, "...and was placed");
    EXPECT(term::sync_pictures(p, m, kBox).empty(), "off, then something more");
}

TEST("pictures: scrolled with the text, a picture moves; scrolled out, it goes") {
    Model m = make(40, 10);
    feed(m, kPlace);
    term::Pictures p = terminal();
    (void)term::sync_pictures(p, m, kBox);
    feed(m, "\r\n\r\n\r\n");
    feed(m, "\x1b[10;1H\r\n");  // one row up
    const std::string moved = term::sync_pictures(p, m, kBox);
    EXPECT(moved.find("a=d,d=i,i=") != std::string::npos && moved.find("a=p,") != std::string::npos, "it didn't move: '%s'", moved.c_str());
    EXPECT(moved.find("a=t,") == std::string::npos, "the pixels were sent again for a move");
    for (int i = 0; i < 12; ++i) feed(m, "\r\n");
    const std::string gone = term::sync_pictures(p, m, kBox);
    EXPECT(gone.find("a=p,") == std::string::npos, "a picture scrolled off the screen is still placed");
}

TEST("pictures: cut to the frame -- the part outside it isn't shown") {
    Model m = make(40, 10);
    feed(m, kPlace);  // 3 x 2 cells at the top left
    term::Pictures p = terminal();
    term::PictureBox box = kBox;
    box.w = 2;  // the frame is two cells wide: a third of the picture is outside
    box.h = 1;
    const std::string out = term::sync_pictures(p, m, box);
    EXPECT(out.find("a=p,") != std::string::npos, "nothing of it shown: '%s'", out.c_str());
    // the picture is 30 px wide on the terminal, 20 of them inside the frame: 1 of the image's 2 px
    EXPECT(out.find(",w=1,h=1") != std::string::npos, "not cut to the frame: '%s'", out.c_str());
}

TEST("pictures: one wider than its frame, with no size in cells, is cut at the frame's edge") {
    Model m = make(20, 10);  // 200 x 200 px of screen, in a frame 20 cells wide
    feed(m, std::string("\x1b_Ga=T,f=32,s=250,v=3,i=4;") + std::string(4000, 'A') + "\x1b\\");
    term::Pictures p = terminal();
    const term::PictureBox box{1, 7, 5, 2, 20, 10, 0};
    const std::string out = term::sync_pictures(p, m, box);
    EXPECT(out.find("a=p,") != std::string::npos, "nothing placed: '%s'", out.c_str());
    const auto at = out.find("w=");
    EXPECT(at != std::string::npos && std::atoi(out.c_str() + at + 2) <= 200 && std::atoi(out.c_str() + at + 2) > 0, "not cut to 200 px: '%s'", out.c_str());
}

TEST("pictures: a terminal that doesn't draw them is sent nothing") {
    Model m = make(40, 10);
    feed(m, kPlace);
    term::Pictures p;  // kitty off, no cell
    EXPECT(term::sync_pictures(p, m, kBox).empty(), "a picture was sent to a terminal that can't show it");
    p.kitty = true;  // ...and one whose cell is unknown
    EXPECT(term::sync_pictures(p, m, kBox).empty(), "sent with no cell size");
}

TEST("pictures: clearing takes every placement off and the next sync puts them back") {
    Model m = make(40, 10);
    feed(m, kPlace);
    term::Pictures p = terminal();
    (void)term::sync_pictures(p, m, kBox);
    EXPECT(term::clear_pictures(p).find("a=d,d=a") != std::string::npos, "not cleared");
    EXPECT(term::clear_pictures(p).empty(), "cleared twice");
    const std::string again = term::sync_pictures(p, m, kBox);
    EXPECT(again.find("a=p,") != std::string::npos && again.find("a=t,") == std::string::npos, "put back: '%s'", again.c_str());
}

TEST("pictures: pixels the model decoded from a PNG are sent as RGBA") {
    term::install_image_decoders();
    Model m = make(40, 10);
    // a 1x1 red PNG
    feed(m, "\x1b_Ga=T,f=100,i=3;iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/iZk9HQAAAABJRU5ErkJggg==\x1b\\");
    term::Pictures p = terminal();
    const std::string out = term::sync_pictures(p, m, kBox);
    EXPECT(out.find("a=t,f=32,s=1,v=1,") != std::string::npos, "the PNG wasn't decoded and sent: '%s'", out.c_str());
}

namespace {
/// The id the first transmission in `out` names.
std::uint32_t sent_id(const std::string& out) {
    const auto at = out.find("a=t,");
    const auto i = at == std::string::npos ? at : out.find(",i=", at);
    return i == std::string::npos ? 0 : static_cast<std::uint32_t>(std::strtoul(out.c_str() + i + 3, nullptr, 10));
}
}  // namespace

TEST("pictures: one the terminal refused is sent again, under a new id -- twice at most") {
    Model m = make(40, 10);
    feed(m, kPlace);
    term::Pictures p = terminal();
    std::string out = term::sync_pictures(p, m, kBox);
    std::uint32_t id = sent_id(out);
    EXPECT(id >= proto::kPictureIdBase, "id %u isn't one of ours", id);
    EXPECT(out.find("q=1") != std::string::npos, "the terminal wouldn't say it refused");
    EXPECT(!term::refuse_picture(p, id + 1000), "an answer about another picture changed something");
    for (int k = 0; k < 2; ++k) {
        EXPECT(term::refuse_picture(p, id), "refusal %d wasn't taken", k + 1);
        EXPECT(!term::refuse_picture(p, id), "the same refusal counted twice");
        out = term::sync_pictures(p, m, kBox);
        const std::uint32_t again = sent_id(out);
        EXPECT(again != 0 && again != id, "not sent again under a new id: %s", out.c_str());
        EXPECT(out.find("a=p,") != std::string::npos, "not placed again");
        id = again;
    }
    EXPECT(!term::refuse_picture(p, id), "a third refusal still asked for it again");
    EXPECT(term::sync_pictures(p, m, kBox).empty(), "the picture the terminal won't take is sent again and again");
}

TEST("replies: a terminal's kitty graphics answer is an answer, never typing") {
    namespace r = maya::replies;
    const std::string_view ok = "\x1b_Gi=31;OK\x1b\\", bad = "\x1b_Gi=31;ENOTSUPPORTED:no\x1b\\";
    CHECK(r::reply_length(ok) == ok.size());
    CHECK(r::decode(ok).kind == r::Reply::Kind::graphics && r::decode(ok).mode_value == 1);
    CHECK(r::reply_length(bad) == bad.size());
    CHECK(r::decode(bad).kind == r::Reply::Kind::graphics && r::decode(bad).mode_value == 0);
    CHECK(r::reply_length(ok.substr(0, 9)) == 0);               // (the rest is still coming)
    CHECK(r::decode(ok).mode == 31 && r::decode(r::ask_graphics).mode == r::kGraphicsProbeId);  // (whose question: a program's is the program's)
    CHECK(r::reply_length("\x1b_Xjunk\x1b\\") == r::kNotAReply);  // (someone else's APC)
    CHECK(r::reply_length("\x1b_") == 0);
    const std::string_view lost = "\x1b_Gi=1510000001,p=3;ENOENT:gone\x1b\\";  // (an error for a picture of zero's: its id, from `i=`)
    CHECK(r::reply_length(lost) == lost.size() && r::decode(lost).mode == 1510000001 && r::decode(lost).mode_value == 0);
}

TEST("png: a picture over the caller's pixel budget is refused before its pixels are made") {
    // a 1x1 red PNG
    const std::string b64 = "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/iZk9HQAAAABJRU5ErkJggg==";
    std::string png;
    std::uint32_t acc = 0;
    int bits = 0;
    for (const char c : b64) {
        const char* at = c == '=' ? nullptr : std::strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/", c);
        if (!at) continue;
        acc = (acc << 6) | static_cast<std::uint32_t>(at - "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/");
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            png += static_cast<char>((acc >> bits) & 255);
        }
    }
    int w = 0, h = 0;
    std::vector<std::uint8_t> rgba;
    const auto* d = reinterpret_cast<const std::uint8_t*>(png.data());
    CHECK(term::decode_png(d, png.size(), w, h, rgba, 1));
    CHECK(!term::decode_png(d, png.size(), w, h, rgba, 0));
}
