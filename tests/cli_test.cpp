#include "zero/core/cli.hpp"
#include "zt.hpp"

using namespace zero;

namespace {
struct [[= cli::doc("attach to a session"), = cli::alias("a")]] attach {
    [[= cli::doc("session name"), = cli::positional{}]] std::string name;
    [[= cli::doc("don't create"), = cli::flag('x')]] bool no_create = false;
    [[= cli::doc("history rows")]] std::uint32_t history = 0;
};
struct [[= cli::doc("run a command")]] run_cmd {
    [[= cli::positional{}]] std::vector<std::string> argv;
};
struct [[= cli::doc("show this help"), = cli::alias("-h"), = cli::alias("--help")]] help {};
using Cmd = std::variant<attach, run_cmd, help>;

template <std::size_t N>
std::expected<Cmd, std::string> parse(const char* const (&a)[N]) {
    std::vector<char*> v;
    for (auto* s : a) v.push_back(const_cast<char*>(s));
    return cli::parse<Cmd>(static_cast<int>(v.size()), v.data());
}
}  // namespace

TEST("cli: subcommand, alias, flags, positional") {
    auto r = parse({"zero", "a", "work", "-x", "--history=50"});
    CHECK(r.has_value());
    if (!r) return;
    auto& at = std::get<attach>(*r);
    CHECK(at.name == "work");
    CHECK(at.no_create);
    CHECK(at.history == 50u);
}

TEST("cli: default command, --no- switches, -- rest") {
    auto r = parse({"zero", "--no-no-create", "--history", "7"});
    CHECK(r && std::get<attach>(*r).history == 7u);
    auto r2 = parse({"zero", "run-cmd", "--", "ls", "-la"});
    CHECK(r2 && std::get<run_cmd>(*r2).argv == std::vector<std::string>{"ls", "-la"});
}

TEST("cli: errors are values") {
    CHECK(!parse({"zero", "attach", "--bogus"}));
    CHECK(!parse({"zero", "attach", "--history", "abc"}));
    CHECK(!parse({"zero", "nope"}));
    const auto h = cli::help<Cmd>("zero");
    CHECK(h.find("attach to a session") != std::string::npos);
    CHECK(h.find("--history") != std::string::npos);
    CHECK(h.find("run-cmd") != std::string::npos);
}

TEST("cli: a dashed alias picks its command; other options still go to the first") {
    auto r = parse({"zero", "--help"});
    CHECK(r && std::holds_alternative<help>(*r));
    auto r2 = parse({"zero", "-h"});
    CHECK(r2 && std::holds_alternative<help>(*r2));
    auto r3 = parse({"zero", "-x"});
    CHECK(r3 && std::get<attach>(*r3).no_create);
    CHECK(!parse({"zero", "--nope"}));
}
