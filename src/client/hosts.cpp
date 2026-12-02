#include "zero/client/hosts.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sys/stat.h>

namespace zero::client {

namespace {

std::string hosts_path() {
    if (const char* s = std::getenv("ZERO_SOCKET"); s && *s) return std::string(s) + ".hosts";
    if (const char* x = std::getenv("XDG_STATE_HOME"); x && *x) return std::string(x) + "/zero/hosts";
    if (const char* h = std::getenv("HOME"); h && *h) return std::string(h) + "/.local/state/zero/hosts";
    return {};
}

std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

void save(const std::vector<Known>& hosts) {
    const std::string p = hosts_path();
    if (p.empty()) return;
    for (std::size_t i = 1; i < p.size(); ++i)
        if (p[i] == '/') ::mkdir(p.substr(0, i).c_str(), 0700);
    {
        std::ofstream f(p + ".tmp", std::ios::trunc);
        for (const auto& k : hosts) f << k.host << '\t' << k.last_ms << '\t' << k.window << '\n';
    }
    std::rename((p + ".tmp").c_str(), p.c_str());
}

}  // namespace

std::vector<Known> load_hosts() {
    std::vector<Known> out;
    std::ifstream f(hosts_path());
    std::string line;
    while (std::getline(f, line)) {
        const auto a = line.find('\t');
        const auto b = a == line.npos ? line.npos : line.find('\t', a + 1);
        if (b == line.npos) continue;
        Known k{line.substr(0, a), 0, line.substr(b + 1)};
        std::from_chars(line.data() + a + 1, line.data() + b, k.last_ms);
        if (!k.host.empty()) out.push_back(std::move(k));
    }
    std::ranges::sort(out, [](const Known& x, const Known& y) { return x.last_ms > y.last_ms; });
    return out;
}

void remember_host(const std::string& host, const std::string& window) {
    auto hosts = load_hosts();
    std::erase_if(hosts, [&](const Known& k) { return k.host == host; });
    hosts.insert(hosts.begin(), {host, now_ms(), window});
    if (hosts.size() > 30) hosts.resize(30);
    save(hosts);
}

void forget_host(const std::string& host) {
    auto hosts = load_hosts();
    std::erase_if(hosts, [&](const Known& k) { return k.host == host; });
    save(hosts);
}

std::string ago_text(std::int64_t then) {
    const auto s = (now_ms() - then) / 1000;
    if (s < 60) return "just now";
    if (s < 3600) return std::to_string(s / 60) + "m ago";
    if (s < 86400) return std::to_string(s / 3600) + "h ago";
    return std::to_string(s / 86400) + "d ago";
}

}  // namespace zero::client
