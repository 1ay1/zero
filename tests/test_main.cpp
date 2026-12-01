#include <chrono>

#include "zt.hpp"

int main(int argc, char** argv) {
    const std::string_view filter = argc > 1 ? argv[1] : "";
    int ran = 0;
    for (auto& c : zt::registry()) {
        if (!filter.empty() && std::string_view(c.name).find(filter) == std::string_view::npos) continue;
        const int before = zt::failures();
        const auto t0 = std::chrono::steady_clock::now();
        c.fn();
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0);
        std::printf("%s %-50s %8lld us\n", zt::failures() == before ? "ok  " : "FAIL", c.name,
                    static_cast<long long>(us.count()));
        ++ran;
    }
    std::printf("%d tests, %d failures\n", ran, zt::failures());
    return zt::failures() == 0 ? 0 : 1;
}
