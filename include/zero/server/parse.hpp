#pragma once
// zero::server::Parser -- tabs' output parsed off the main thread.
//
// In a flood the server did two things with every byte: pass it on to the
// terminals showing the tab (a filter, cheap) and fold it into the tab's own
// copy of the screen (toe's parser, most of the server's time). Only the
// first is on the path to your screen. So the main thread forwards and hands
// the bytes here; a worker thread folds them in, while the main thread reads
// the next batch -- the two overlap on two cores.
//
// The rule that keeps it safe: while a tab has bytes here, only the worker
// touches its screen. The main thread calls settle() before anything else
// reads a screen (every handler but the flood path does, first thing), and
// what parsing found that the server must act on -- replies to send back to
// the program, a bell, a new title, a finished command -- comes back as a
// Done, collected by take() when the worker pokes fd().
//
// ZERO_SYNC_PARSE=1: no thread; everything is parsed inline, as before.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <toe/term/update.hpp>

#include "zero/core/id.hpp"

namespace zero::server {

class Parser {
public:
    /// What one batch of a tab's output told the server.
    struct Done {
        TabId tab;
        std::vector<std::string> replies;  // for the program (answers to its queries)
        bool bell = false;
        bool title = false;               // the title changed
        std::uint64_t cmd_id = 0;         // the last finished command, when it's a new one
        bool cmd_ok = false;
        int cmd_exit = -1;
        std::int64_t cmd_ms = 0;
        std::string cmd_text;             // what was typed (its rows' text)
    };

    static Parser& get();

    [[nodiscard]] bool threaded() const noexcept { return threaded_; }
    /// The read end the host watches: readable when take() has something.
    [[nodiscard]] int fd() const noexcept { return wake_[0]; }

    /// Hand a batch over (the worker parses it, in order).
    void submit(TabId tab, std::shared_ptr<toe::term::Model> term, std::string bytes, std::int64_t now_ms);
    /// Parse now, on this thread (the worker must be idle: settle() first).
    Done parse_now(TabId tab, toe::term::Model& term, std::string_view bytes, std::int64_t now_ms);
    /// Wait until everything handed over is parsed.
    void settle();
    /// Wait until fewer than `bytes` are waiting (a flood can't run ahead).
    void wait_below(std::size_t bytes);
    /// What parsing found, oldest first; empties the pipe too.
    std::vector<Done> take();

private:
    Parser();
    struct Impl;
    Impl* impl_;
    bool threaded_ = false;
    int wake_[2] = {-1, -1};
};

}  // namespace zero::server
