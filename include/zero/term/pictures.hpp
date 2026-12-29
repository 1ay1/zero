// Pictures in frames. A tab with one frame passes its program's bytes through,
// images included: the terminal draws what the program sent. A split tab is
// composed by the server from each frame's screen model, and a model keeps no
// bytes -- so its pictures (kitty graphics, sixel, iTerm2: toe decodes them
// all to pixels) are drawn again, here, as kitty graphics, for a terminal that
// said it draws them (proto::Pixels).
//
// Per terminal the server keeps what it has put on it: which images it
// transmitted (a picture's pixels cross once, again only when they change) and
// which placements each frame shows. A frame's update compares the model's
// pictures with those and sends only the difference.
#pragma once

#include <toe/term/update.hpp>

#include <zero/proto/protocol.hpp>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace zero::term {

struct Pictures {
    /// toe numbers a screen's images from 1, each screen apart: a picture is
    /// named by the tab's buffer, which of its two screens, and that number.
    struct Image {
        std::uint32_t buffer = 0;
        bool alt = false;
        std::uint64_t key = 0;
        auto operator<=>(const Image&) const = default;
    };
    struct Sent {
        std::uint32_t id = 0;        // what the terminal knows it as
        std::uint64_t version = 0;   // toe's, bumped when its pixels change
        std::size_t bytes = 0;       // what it costs the terminal to hold
    };
    /// One placement on the terminal.
    struct Placed {
        std::uint32_t image = 0, place = 0;
        int col = 0, row = 0;        // the cell it starts in (outer terminal, 0-based)
        int x = 0, y = 0;            // px into that cell
        int sx = 0, sy = 0, sw = 0, sh = 0;  // the part of the image shown (image px)
        int c = 0, r = 0;            // cells it is stretched over (0: its own size)
        std::int32_t z = 0;
        bool same(const Placed& o) const noexcept {
            return image == o.image && col == o.col && row == o.row && x == o.x && y == o.y && sx == o.sx && sy == o.sy && sw == o.sw &&
                   sh == o.sh && c == o.c && r == o.r && z == o.z;
        }
    };

    bool kitty = false;              // the terminal draws kitty graphics, and its cell is known
    int cell_w = 0, cell_h = 0;      // ...in px
    std::map<Image, Sent> sent;
    std::size_t sent_bytes = 0;      // all of them
    std::map<std::uint32_t, std::vector<Placed>> placed;  // by frame
    std::uint32_t next_image = proto::kPictureIdBase, next_place = 1;
    std::map<Image, int> refused;  // how often the terminal turned a picture away (it is sent again, twice)
};

/// Where a frame is: its rectangle on the terminal (cells, 0-based), which of
/// its buffer's screen rows is the first shown (a frame shorter than the
/// screen shows the part with the cursor), and which of its columns.
struct PictureBox {
    std::uint32_t frame = 0, buffer = 0;
    int x = 0, y = 0, w = 0, h = 0, top = 0, left = 0;
};

/// Teach toe (once, at start) to decode what programs send: PNG, and zlib for
/// compressed pixels. Not the files a program names (t=f / t=t / t=s): the
/// server would read them, a FIFO could stall it, and the terminal that shows a
/// picture is the one to open them.
void install_image_decoders();

/// What the terminal needs, for this frame to show the model's pictures as
/// they are now. Empty when nothing changed (and for a terminal that doesn't
/// draw them).
[[nodiscard]] std::string sync_pictures(Pictures& p, const toe::term::Model& m, const PictureBox& box);

/// Every placement off the terminal (the screen was cleared, the tab is left,
/// a panel opens): forgotten here too, so the next sync puts them back.
/// Images stay with the terminal -- they're sent once.
[[nodiscard]] std::string clear_pictures(Pictures& p);

/// Free the terminal's copy of the images this buffer's screens no longer
/// have (a program deleted them, toe's quota evicted them).
[[nodiscard]] std::string prune_pictures(Pictures& p, const toe::term::Model& m, std::uint32_t buffer);

/// The terminal turned picture `id` away (it answered with an error): forget
/// that it has it and where it was placed, so the next sync sends it again --
/// twice at most (a terminal that keeps refusing is left alone). True when
/// the frames showing it need painting.
[[nodiscard]] bool refuse_picture(Pictures& p, std::uint32_t id);

/// Free every image of a buffer that is gone (its tab closed).
[[nodiscard]] std::string drop_pictures(Pictures& p, std::uint32_t buffer);

}  // namespace zero::term
