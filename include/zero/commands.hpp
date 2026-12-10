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

struct [[= doc("open a window here (default: most recently used across terminals, or a new one)"), = alias("a"), = alias("attach")]] open {
    [[= doc("window name (created if missing)"), = positional{}]] std::string name;
    [[= doc("fail instead of creating the window"), = flag('x')]] bool no_create = false;
    [[= doc("prefix key: ctrl + this letter"), = flag('p')]] std::string prefix;
    [[= doc("scrollback rows to replay on attach (0 = all)")]] std::uint32_t history = 0;
    [[= doc("resume token: come back to the window it last showed (zero ssh uses it)")]] std::string handle;
};

struct [[= doc("open a new window (-d: keep it in the background)"), = alias("n")]] new_ {
    [[= doc("window name"), = positional{}]] std::string name;
    [[= doc("don't attach"), = flag('d')]] bool detached = false;
    [[= doc("prefix key: ctrl + this letter"), = flag('p')]] std::string prefix;
    [[= doc("command to run instead of your shell (after --)"), = positional{}]] std::vector<std::string> command;
};

struct [[= doc("list windows and their tabs"), = alias("ls")]] list {
    [[= doc("one tab-separated line per window and tab (for scripts, and zero ssh's menu)")]] bool tsv = false;
};

struct [[= doc("close a window and all its tabs"), = alias("kill")]] close {
    [[= doc("window name"), = positional{}]] std::string name;
};

struct [[= doc("rename a window")]] rename {
    [[= doc("current name"), = positional{}]] std::string from;
    [[= doc("new name"), = positional{}]] std::string to;
};

struct [[= doc("open a window on another machine over ssh (installs zero there if needed)")]] ssh {
    [[= doc("[user@]host"), = positional{}]] std::string host;
    [[= doc("window name"), = positional{}]] std::string name;
    [[= doc("prefix key on the remote end"), = flag('p')]] std::string prefix;
    [[= doc("don't copy this zero binary over if the host lacks one")]] bool no_install = false;
};

struct [[= doc("close every window and stop the server")]] kill_server {};

struct [[= doc("run the server (normally started for you)")]] server {
    [[= doc("stay in the foreground, log to stderr"), = flag('f')]] bool foreground = false;
    [[= doc("(internal) take over from the server that exec'd this one")]] int handoff = -1;
};

struct [[= doc("restart the server (programs survive on Linux/macOS; Windows restores fresh shells)")]] restart_server {};

struct [[= doc("print every command, key and setting as Markdown (the manual's reference)")]] reference {};

struct [[= doc("show the version")]] version {};
struct [[= doc("show this help"), = alias("-h"), = alias("--help")]] help {};

using Command = std::variant<open, new_, list, close, rename, ssh, kill_server, restart_server, server, reference, version, help>;

}  // namespace zero::commands
