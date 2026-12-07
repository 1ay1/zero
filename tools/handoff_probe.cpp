// tools/handoff_probe.cpp — ask the server on $ZERO_SOCKET to hand over to
// `exe` (the frozen request any zero understands), for testing the hand-off
// without building another version.
#include <maya/runtime.hpp>

#include <cstdio>
#include <cstdlib>

#include "zero/proto/protocol.hpp"
#include "zero/sys/sys.hpp"

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    auto path = zero::sys::socket_path();
    if (!path) return 1;
    auto s = zero::sys::connect_at(*path);
    if (!s) return std::fprintf(stderr, "no server\n"), 1;
    const std::string req = zero::proto::handoff_request(argv[1]);
    if (!s->write_all(req.data(), req.size())) return 1;
    char buf[64];
    for (int i = 0; i < 50; ++i) {  // until the server has read it and closed
        auto n = s->read_blocking(buf, sizeof buf, 100);
        if (!n || *n == 0) break;
    }
    return 0;
}
