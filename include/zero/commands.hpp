#pragma once
// zero's command line: each subcommand is a struct, each field an option.
// Parsing and `zero help` are generated from these declarations by
// reflection (core/cli.hpp); there's no other list of commands to keep in sync.

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

#include "zero/core/cli.hpp"

namespace zero::commands {

using cli::alias;
using cli::doc;
using cli::flag;
using cli::positional;

struct [[= doc("attach to a session (the most recent, or a new one)"), = alias("a")]] attach {
    [[= doc("session name (created if missing)"), = positional{}]] std::string name;
    [[= doc("fail instead of creating the session"), = flag('x')]] bool no_create = false;
    [[= doc("prefix key: ctrl + this letter"), = flag('p')]] std::string prefix;
    [[= doc("scrollback rows to replay on attach (0 = all)")]] std::uint32_t history = 0;
};

struct [[= doc("start a new session and attach (-d: leave it detached)"), = alias("n")]] new_ {
    [[= doc("session name"), = positional{}]] std::string name;
    [[= doc("don't attach"), = flag('d')]] bool detached = false;
    [[= doc("prefix key: ctrl + this letter"), = flag('p')]] std::string prefix;
    [[= doc("command to run instead of your shell (after --)"), = positional{}]] std::vector<std::string> command;
};

struct [[= doc("list sessions"), = alias("ls")]] list {};

struct [[= doc("end a session"), = alias("k")]] kill {
    [[= doc("session name"), = positional{}]] std::string name;
};

struct [[= doc("rename a session")]] rename {
    [[= doc("current name"), = positional{}]] std::string from;
    [[= doc("new name"), = positional{}]] std::string to;
};

struct [[= doc("attach to a session on another machine over ssh (installs zero there if needed)")]] ssh {
    [[= doc("[user@]host"), = positional{}]] std::string host;
    [[= doc("session name"), = positional{}]] std::string name;
    [[= doc("prefix key on the remote end"), = flag('p')]] std::string prefix;
    [[= doc("don't copy this zero binary over if the host lacks one")]] bool no_install = false;
};

struct [[= doc("end every session and stop the server")]] kill_server {};

struct [[= doc("run the server (normally started for you)")]] server {
    [[= doc("stay in the foreground, log to stderr"), = flag('f')]] bool foreground = false;
};

struct [[= doc("show the version")]] version {};
struct [[= doc("show this help"), = alias("-h"), = alias("--help")]] help {};

using Command = std::variant<attach, new_, list, kill, rename, ssh, kill_server, server, version, help>;

}  // namespace zero::commands
