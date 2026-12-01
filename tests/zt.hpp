#pragma once
// A tiny test harness: no framework dependency, compiles in a blink.

#include <cstdio>
#include <functional>
#include <source_location>
#include <string>
#include <string_view>
#include <vector>

namespace zt {

struct Case {
    const char* name;
    std::function<void()> fn;
};

inline std::vector<Case>& registry() {
    static std::vector<Case> r;
    return r;
}
inline int& failures() {
    static int f = 0;
    return f;
}

struct Reg {
    Reg(const char* n, std::function<void()> f) { registry().push_back({n, std::move(f)}); }
};

inline void check(bool ok, std::string_view what, std::source_location loc = std::source_location::current()) {
    if (ok) return;
    ++failures();
    std::fprintf(stderr, "  FAIL %s:%u: %.*s\n", loc.file_name(), loc.line(), static_cast<int>(what.size()),
                 what.data());
}

}  // namespace zt

#define ZT_CAT2(a, b) a##b
#define ZT_CAT(a, b) ZT_CAT2(a, b)
#define TEST(name)                                                          \
    static void ZT_CAT(zt_fn_, __LINE__)();                                 \
    static ::zt::Reg ZT_CAT(zt_reg_, __LINE__){name, &ZT_CAT(zt_fn_, __LINE__)}; \
    static void ZT_CAT(zt_fn_, __LINE__)()
#define CHECK(...) ::zt::check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__)
