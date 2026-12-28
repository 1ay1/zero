#include <cstdio>
#include <cstdlib>

#include "zero/client/client.hpp"
#include "zero/commands.hpp"
#include "zero/oneshot.hpp"
#include "zero/server/server.hpp"
#include "zero/sys/sys.hpp"

#ifndef ZERO_VERSION
#define ZERO_VERSION "0.1.0"
#endif

using namespace zero;
namespace cmd = zero::commands;

namespace {

char prefix_from(const std::string& opt) {
    std::string p = opt;
    if (p.empty())
        if (const char* e = std::getenv("ZERO_PREFIX")) p = e;
    if (p.starts_with("C-") || p.starts_with("c-") || p.starts_with("^")) p = p.substr(p[0] == '^' ? 1 : 2);
    if (p.size() == 1 && ((p[0] >= 'a' && p[0] <= 'z') || p[0] == '\\' || p[0] == ']' || p[0] == '^' || p[0] == '_'))
        return p[0];
    if (p.size() == 1 && p[0] >= 'A' && p[0] <= 'Z') return static_cast<char>(p[0] + 32);
    if (!p.empty()) std::fprintf(stderr, "zero: prefix must be one letter (ctrl + it); using your setting\n");
    return 0;  // none given: the ⚙ setting decides
}

std::string cwd() { return sys::current_dir(); }

int usage() {
    std::printf("\x1b[1;35m⚡ zero\x1b[0m \x1b[2m%s\x1b[0m — windows and tabs that survive, scrollback that's yours\n\n", ZERO_VERSION);
    std::fputs(cli::help<cmd::Command>("zero").c_str(), stdout);
    std::printf("\n  \x1b[2mzero <name>\x1b[0m is short for \x1b[2mzero attach <name>\x1b[0m. "
                "Inside zero press \x1b[1mctrl+a ?\x1b[0m for keys.\n");
    return 0;
}

struct Run {
    int operator()(const cmd::open& a) const {
        return client::attach({.window = a.name,
                               .create = !a.no_create,
                               .prefix = prefix_from(a.prefix),
                               .history = a.history,
                               .command = {},
                               .version = ZERO_VERSION});
    }
    int operator()(const cmd::new_& n) const {
        if (n.detached) return oneshot::create_detached(n.name, n.command, cwd());
        return client::attach({.window = n.name, .create = true, .prefix = prefix_from(n.prefix), .history = 0, .command = n.command, .version = ZERO_VERSION});
    }
    int operator()(const cmd::list& l) const { return oneshot::list(l.tsv); }
    int operator()(const cmd::close& k) const { return oneshot::kill(k.name); }
    int operator()(const cmd::rename& r) const { return oneshot::rename(r.from, r.to); }
    int operator()(const cmd::env& e) const { return oneshot::env(e.shell); }
    int operator()(const cmd::kill_server&) const { return oneshot::kill_server(); }
    int operator()(const cmd::server& s) const { return server::run_server(s.foreground, s.handoff); }
    int operator()(const cmd::restart_server&) const { return oneshot::restart_server(); }
    int operator()(const cmd::reference&) const { return oneshot::reference(); }
    int operator()(const cmd::version&) const {
        std::printf("zero %s\n", ZERO_VERSION);
        return 0;
    }
    int operator()(const cmd::help&) const { return usage(); }
};

}  // namespace

int main(int argc, char** argv) {
    // (Windows: argv arrives in the ANSI code page; every path and name in
    // zero is UTF-8, so take the command line as the OS has it.)
    const auto args = maya::platform::utf8_args(argc, argv);
    // (and what it prints is UTF-8: "·" and "⌃A" as themselves, not as the
    // console's code page reads them -- put back as it was at exit)
    maya::platform::utf8_console();
    argc = static_cast<int>(args.size());
    std::vector<char*> av;
    for (const auto& a : args) av.push_back(const_cast<char*>(a.c_str()));
    av.push_back(nullptr);
    argv = av.data();
    auto parsed = cli::parse<cmd::Command>(argc, argv);
    if (!parsed) {
        // `zero work` → open the window "work"
        if (argc == 2 && argv[1][0] != '-' && parsed.error().starts_with("unknown command")) {
            cmd::open a;
            a.name = argv[1];
            return Run{}(a);
        }
        std::fprintf(stderr, "zero: %s\n", parsed.error().c_str());
        return 2;
    }
    return std::visit(Run{}, *parsed);
}
