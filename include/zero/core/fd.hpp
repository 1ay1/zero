#pragma once
// A move-only owning file descriptor. Closing is the destructor's job, so no
// path can leak or double-close one.

#include <utility>

namespace zero {

class Fd {
public:
    constexpr Fd() noexcept = default;
    constexpr explicit Fd(int fd) noexcept : fd_{fd} {}
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& o) noexcept : fd_{std::exchange(o.fd_, -1)} {}
    Fd& operator=(Fd&& o) noexcept {
        if (this != &o) reset(std::exchange(o.fd_, -1));
        return *this;
    }
    ~Fd() { reset(); }

    [[nodiscard]] int get() const noexcept { return fd_; }
    [[nodiscard]] explicit operator bool() const noexcept { return fd_ >= 0; }
    [[nodiscard]] int release() noexcept { return std::exchange(fd_, -1); }
    void reset(int fd = -1) noexcept;

private:
    int fd_ = -1;
};

namespace sys {
bool set_nonblocking(int fd) noexcept;
bool set_cloexec(int fd) noexcept;
/// write() all of `data`, retrying EINTR; false on any other error.
bool write_all(int fd, const char* data, std::size_t n) noexcept;
}  // namespace sys

}  // namespace zero
