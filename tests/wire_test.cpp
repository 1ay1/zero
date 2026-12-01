#include "zero/proto/protocol.hpp"
#include "zt.hpp"

using namespace zero;

namespace {
template <class T>
T roundtrip(const T& v) {
    std::string buf;
    wire::append_frame(buf, v);
    wire::FrameReader<T> fr;
    // feed one byte at a time: framing must survive any split
    std::optional<T> got;
    for (char c : buf) {
        fr.feed(std::string_view(&c, 1));
        auto r = fr.next();
        if (!r) return T{};
        if (*r) got = std::move(**r);
    }
    return got.value_or(T{});
}

struct NoWire {
    int* p;
};
}  // namespace

static_assert(wire::Wire<proto::Hello>);
static_assert(!wire::Wire<NoWire>, "a raw pointer must not be encodable");
static_assert(wire::fingerprint<proto::Hello>() != wire::fingerprint<proto::Resize>());
static_assert(wire::fingerprint<proto::ClientMsg>() == wire::fingerprint<proto::ClientMsg>());

TEST("wire: hello roundtrip, byte-at-a-time") {
    proto::Hello h{.mode = proto::HelloMode::query,
                   .size = {211, 57},
                   .session = "wörk",
                   .create = false,
                   .cwd = "/tmp",
                   .term = "xterm-kitty",
                   .colorterm = "truecolor",
                   .history = 1234};
    auto back = roundtrip(proto::ClientMsg{h});
    auto* p = std::get_if<proto::Hello>(&back);
    CHECK(p != nullptr);
    if (!p) return;
    CHECK(p->mode == proto::HelloMode::query);
    CHECK(p->size == h.size);
    CHECK(p->session == "wörk");
    CHECK(!p->create);
    CHECK(p->history == 1234u);
    CHECK(p->colorterm == "truecolor");
}

TEST("wire: nested vectors and variants") {
    proto::Sessions s;
    for (int i = 0; i < 3; ++i) {
        proto::SessionInfo si;
        si.id = static_cast<std::uint32_t>(i + 1);
        si.name = "s" + std::to_string(i);
        si.bell = i == 1;
        si.preview = {"a", "bb", std::string(1000, 'x')};
        s.list.push_back(si);
    }
    auto back = roundtrip(proto::ServerMsg{s});
    auto* p = std::get_if<proto::Sessions>(&back);
    CHECK(p && p->list.size() == 3);
    if (!p || p->list.size() != 3) return;
    CHECK(p->list[1].bell && !p->list[0].bell);
    CHECK(p->list[2].name == "s2");
    CHECK(p->list[2].preview.at(2).size() == 1000);
}

TEST("wire: corrupt input is an error, never UB") {
    wire::FrameReader<proto::ClientMsg> fr;
    std::string bad;
    const std::uint32_t n = 3;
    bad.append(reinterpret_cast<const char*>(&n), 4);
    bad.append("\xfe\x00\x00", 3);  // variant tag 254
    fr.feed(bad);
    auto r = fr.next();
    CHECK(!r && r.error() == wire::DecodeError::bad_tag);
    CHECK(wire::describe(wire::DecodeError::bad_tag) == "bad_tag");

    wire::FrameReader<proto::ClientMsg> fr2;
    std::string huge;
    const std::uint32_t big = 0xffffffffu;
    huge.append(reinterpret_cast<const char*>(&big), 4);
    fr2.feed(huge);
    auto r2 = fr2.next();
    CHECK(!r2 && r2.error() == wire::DecodeError::too_large);
}
