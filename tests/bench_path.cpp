// zero's hot path, alone: what the server does with a program's output
// (fold it into the tab's emulator, filter it for the terminal) and what the
// client does with it (Outer::program: the mirror, the bar's row), in the
// 128 KiB reads the server makes. Run it under callgrind to see where the
// time goes; run it plain for MB/s.

#include <chrono>
#include <cstdio>
#include <string>

#include <toe/term/update.hpp>

#include "zero/client/client.hpp"
#include "zero/client/outer.hpp"
#include "zero/term/snapshot.hpp"

using namespace zero;

int main(int argc, char** argv) {
    const std::size_t mb = argc > 1 ? std::stoul(argv[1]) : 64;
    std::string blob;
    for (int i = 1; blob.size() < (mb << 20); ++i) {
        char line[256];
        std::snprintf(line, sizeof line, "\x1b[32m[%6d]\x1b[0m compiling src/module_%d.cpp \xe2\x86\x92 obj/%d.o \x1b[2m(%d ms)\x1b[0m %.*s\r\n", i,
                      i % 97, i, i % 900, i % 60, "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx");
        blob += line;
    }
    constexpr std::size_t kChunk = 128 << 10;
    const auto mbs = [&](auto t0, auto t1) { return static_cast<double>(blob.size()) / 1e6 / std::chrono::duration<double>(t1 - t0).count(); };

    // the server: the tab's emulator, and the filter for the terminal
    toe::term::Config cfg;
    cfg.scrollback_lines = 10000;
    toe::term::Model tab{cfg, toe::Extent{120, 40}};
    term::PassFilter filter;
    std::string out;
    auto t0 = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < blob.size(); i += kChunk) (void)toe::term::feed_output(tab, std::string_view(blob).substr(i, kChunk));
    auto t1 = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < blob.size(); i += kChunk) {
        out.clear();
        filter.feed(std::string_view(blob).substr(i, kChunk), out);
    }
    auto t2 = std::chrono::steady_clock::now();
    // the client: the mirror and the bar
    client::Outer o;
    (void)o.attach({120, 40}, 0);
    std::size_t sent = 0;
    for (std::size_t i = 0; i < blob.size(); i += kChunk) sent += o.program(std::string_view(blob).substr(i, kChunk)).size();
    auto t3 = std::chrono::steady_clock::now();
    std::printf("%zu MB: server fold %.0f MB/s, filter %.0f MB/s; client program %.0f MB/s (%zu MB out)\n", mb, mbs(t0, t1), mbs(t1, t2),
                mbs(t2, t3), sent >> 20);

    // A keystroke through the client's Elm loop: the key in (Stdin), its
    // echo back (FromServer Output) -- what one update of each costs.
    {
        client::Client::Model m;
        m.asking.on = true;
        m.asking.full = {120, 40};
        (void)client::Client::update(m, client::Stdin{"\x1b[20;1R", 0});  // the attach answer: settled
        m.window = 1;
        m.tab = 1;
        constexpr int N = 20000;
        const auto k0 = std::chrono::steady_clock::now();
        for (int i = 0; i < N; ++i) (void)client::Client::update(m, client::Stdin{"a", i});
        const auto k1 = std::chrono::steady_clock::now();
        for (int i = 0; i < N; ++i) (void)client::Client::update(m, client::FromServer{proto::Output{i % 70 == 69 ? "\r\n" : "a"}, i});
        const auto k2 = std::chrono::steady_clock::now();
        const auto us = [&](auto a, auto b) { return std::chrono::duration<double, std::micro>(b - a).count() / N; };
        std::printf("client fold: a key %.2f us, its echo %.2f us\n", us(k0, k1), us(k1, k2));
    }
}
