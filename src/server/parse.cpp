// zero::server::Parser: see parse.hpp.
#include "zero/server/parse.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <thread>

namespace zero::server {

namespace {
/// A command's text, its first line, at most `max` columns' worth of bytes.
std::string first_line_of(std::string s, std::size_t max) {
    if (const auto nl = s.find('\n'); nl != std::string::npos) s.resize(nl);
    while (!s.empty() && s.back() == ' ') s.pop_back();
    if (s.size() > max) s = s.substr(0, max - 1) + "…";
    return s;
}
}  // namespace

struct Parser::Impl {
    struct Job {
        TabId tab;
        std::shared_ptr<toe::term::Model> term;
        std::string bytes;
        std::int64_t now_ms = 0;
    };
    std::mutex mu;
    std::condition_variable work, idle;
    std::deque<Job> jobs;
    std::vector<Done> done;
    std::size_t pending = 0;  // bytes handed over, not yet parsed
    bool busy = false;
    bool sleeping = false;    // the worker waits for work (else it'll see the queue anyway)
    int waiters = 0;          // the main thread waits for the worker (settle / wait_below)
    std::thread worker;
};

Parser& Parser::get() {
    static Parser p;
    return p;
}

Parser::Parser() : impl_(new Impl) {
    const char* e = std::getenv("ZERO_SYNC_PARSE");
    threaded_ = !(e && e[0] == '1') && std::thread::hardware_concurrency() > 1 && ::pipe2(wake_, O_CLOEXEC | O_NONBLOCK) == 0;
    if (!threaded_) return;
    impl_->worker = std::thread([this] {
        auto& s = *impl_;
        std::unique_lock lk(s.mu);
        for (;;) {
            s.sleeping = true;
            s.work.wait(lk, [&] { return !s.jobs.empty(); });
            s.sleeping = false;
            Impl::Job j = std::move(s.jobs.front());
            s.jobs.pop_front();
            s.busy = true;
            lk.unlock();
            Done d = parse_now(j.tab, *j.term, j.bytes, j.now_ms);
            const std::size_t n = j.bytes.size();
            j = {};  // (drop the screen's reference outside the lock)
            lk.lock();
            const bool news = !d.replies.empty() || d.bell || d.title || d.cmd_id;
            if (news) {
                const bool was_empty = s.done.empty();
                s.done.push_back(std::move(d));
                if (was_empty) {
                    const char b = 1;
                    (void)!::write(wake_[1], &b, 1);
                }
            }
            s.pending -= n;
            s.busy = false;
            if (s.waiters) s.idle.notify_all();  // (a futex wake only if someone's waiting)
        }
    });
    impl_->worker.detach();  // (it lives as long as the server: exit ends it)
}

void Parser::submit(TabId tab, std::shared_ptr<toe::term::Model> term, std::string bytes, std::int64_t now_ms) {
    auto& s = *impl_;
    bool wake;
    {
        std::lock_guard lk(s.mu);
        s.pending += bytes.size();
        s.jobs.push_back({tab, std::move(term), std::move(bytes), now_ms});
        wake = s.sleeping;
    }
    if (wake) s.work.notify_one();
}

Parser::Done Parser::parse_now(TabId tab, toe::term::Model& tm, std::string_view bytes, std::int64_t now_ms) {
    Done d;
    d.tab = tab;
    const std::string title_before = tm.title;
    for (auto& cmd : toe::term::feed_output(tm, bytes, now_ms)) {
        if (auto* w = std::get_if<toe::WriteChild>(&cmd)) {
            // (an image's answer is the terminal's -- it's the one showing
            // it, and the command went through to it untouched)
            if (!w->bytes.starts_with("\x1b_G")) d.replies.push_back(std::move(w->bytes));
        } else if (std::holds_alternative<toe::RingBell>(cmd)) {
            d.bell = true;
        }
    }
    d.title = tm.title != title_before;
    if (const auto* b = tm.commands.last_completed()) {
        d.cmd_id = b->id;
        d.cmd_ok = b->succeeded();
        d.cmd_exit = b->exit_code.value_or(-1);
        d.cmd_ms = b->duration_ms();
        if (d.cmd_ms >= 3000) d.cmd_text = first_line_of(tm.screen.text_between_abs(b->input_row, b->output_row, b->input_col), 48);
    }
    return d;
}

void Parser::settle() {
    if (!threaded_) return;
    auto& s = *impl_;
    std::unique_lock lk(s.mu);
    ++s.waiters;
    s.idle.wait(lk, [&] { return s.jobs.empty() && !s.busy; });
    --s.waiters;
}

void Parser::wait_below(std::size_t bytes) {
    if (!threaded_) return;
    auto& s = *impl_;
    std::unique_lock lk(s.mu);
    if (s.pending < bytes) return;
    ++s.waiters;
    s.idle.wait(lk, [&] { return s.pending < bytes; });
    --s.waiters;
}

std::vector<Parser::Done> Parser::take() {
    std::vector<Done> out;
    if (!threaded_) return out;
    char buf[64];
    while (::read(wake_[0], buf, sizeof buf) > 0) {}
    std::lock_guard lk(impl_->mu);
    out.swap(impl_->done);
    return out;
}

}  // namespace zero::server
