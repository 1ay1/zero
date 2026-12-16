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
                   .window = "wörk",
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
    CHECK(p->window == "wörk");
    CHECK(!p->create);
    CHECK(p->history == 1234u);
    CHECK(p->colorterm == "truecolor");
}

TEST("wire: nested vectors and variants") {
    proto::Windows s;
    proto::WindowInfo w;
    w.name = "work";
    for (int i = 0; i < 3; ++i) {
        proto::TabInfo ti;
        ti.id = static_cast<std::uint32_t>(i + 1);
        ti.label = "s" + std::to_string(i);
        ti.bell = i == 1;
        ti.screen.rows = {{{"a", 0x112233, proto::kDefaultColor, proto::run_bold}}, {}, {{std::string(1000, 'x')}}};
        w.tabs.push_back(ti);
    }
    s.list.push_back(w);
    auto back = roundtrip(proto::ServerMsg{s});
    auto* p = std::get_if<proto::Windows>(&back);
    CHECK(p && p->list.size() == 1 && p->list[0].tabs.size() == 3);
    if (!p || p->list.size() != 1 || p->list[0].tabs.size() != 3) return;
    const auto& tabs = p->list[0].tabs;
    CHECK(p->list[0].name == "work");
    CHECK(tabs[1].bell && !tabs[0].bell);
    CHECK(tabs[2].label == "s2");
    CHECK(tabs[2].screen.rows.at(2).at(0).text.size() == 1000);
    CHECK(tabs[0].screen.rows.at(0).at(0).fg == 0x112233 && tabs[0].screen.rows[0][0].attr == proto::run_bold);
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

TEST("wire: a count that can't fit in the frame is refused before anything is allocated") {
    // a Windows message: a vector of WindowInfo, claiming 50 million of them in a handful of bytes
    std::string body;
    body.push_back(static_cast<char>(proto::ServerMsg{proto::Windows{}}.index()));
    const std::uint32_t n = 50'000'000;
    body.append(reinterpret_cast<const char*>(&n), 4);
    body.append(16, '\0');
    std::string framed(4, '\0');
    const std::uint32_t len = static_cast<std::uint32_t>(body.size());
    std::memcpy(framed.data(), &len, 4);
    framed += body;
    wire::FrameReader<proto::ServerMsg> fr;
    fr.feed(framed);
    const auto r = fr.next();
    CHECK(!r.has_value());  // truncated, at once
}
