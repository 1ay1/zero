---
title: Architecture
description: How zero is built: Elm-style programs on maya, on jaal.
section: Concepts
order: 105
---

# zero's architecture: Elm, on maya, on jaal

This page is for people reading or changing zero's code. To use zero, you don't need any of it.

## The layers

![zero holds the policy and uses maya and toe; maya runs on jaal, the runtime that owns the event loop and all concurrency.](diagrams/layers.svg)

- **zero** is policy only: windows, tabs, the bar, the menu, what a key does.
- **maya** owns the real terminal: raw mode and restoring it after a crash, drawing rows at any position, terminal modes and replies. It is also the view and layout library.
- **jaal** is the runtime. It runs the event loop, timers, effects and every thread. Server and client are both `update(Model&, Msg) → Cmd` programs, and effects are plain data the runtime carries out.
- **toe** is the terminal zero emulates: the parser, the screen and its history, painting a screen back to bytes, and key and mouse encoding.

The rules, which CI checks with [tools/hierarchy.sh](https://github.com/1ay1/zero/blob/main/tools/hierarchy.sh):

- zero names **maya** and nothing below it. The runtime comes through `<maya/runtime.hpp>` (`maya::Cmd`, `maya::Sub`, `maya::pure_fx`, `maya::run_on`, `maya::platform::*`), and the build links `maya::runtime`, `maya::maya` and `maya::app`. A `jaal::` or `<jaal/...>` in zero's code fails the build.
- zero starts **no threads and takes no locks** of its own. Work that must happen off the event loop is a `maya::Cmd::task`, which jaal runs, checks and joins.
- zero calls **no OS API** of its own. Every one -- the tabs' terminals, the server's socket, its lock, starting a server, the per-user folders -- is a `maya::platform` capability, so the same code runs on every OS.

## One zero, three operating systems

Each OS-facing piece is a jaal capability: a concept, one backend per OS, and a test every backend passes.

| Capability | Linux, macOS | Windows |
|---|---|---|
| A tab's terminal (`native_pty`) | `posix_openpt` + a double fork: the shell is init's, and the tab ends when its output does | ConPTY over two pipes; the pseudo-console is released (24H2+) or closed when the shell ends, so the tab ends the same way |
| Waiting on everything at once (`native_reactor`) | epoll, kqueue | `WaitForMultipleObjects`, with a reader thread parked on each pipe and `WSAEventSelect` on each socket |
| Client ↔ server (`local_stream`) | AF_UNIX, with SCM_RIGHTS for direct input | AF_UNIX (Windows 10 1803+), no handle passing |
| The terminal zero runs in (`maya::SharedTty`) | termios raw mode, SIGWINCH, a signal-handler rescue | console VT modes, resize records, win32-input-mode keys decoded, an exception-filter rescue |
| Upgrades (`exec_keeping`) | exec in place: every program keeps running | the windows written down, the new server started on them |

The tests that pin these down run on Windows too: jaal's platform suite, and `zero_smoke`, which runs the real zero in a pseudo-console. See [zero on Windows](windows.md).

## Everything interactive is an Elm program

| Program | Host | Draws with |
|---|---|---|
| `Client` (a window in your terminal) | zero's own host: stdin, the server socket, signals | maya elements, rasterised and placed at any row (inline, sharing the terminal with the program) |
| `Server` (windows, tabs, ptys) | zero's own host: the listening socket, clients, ptys | -- |
| `zero ssh` host picker | maya's terminal host (`maya::run`, inline) | maya |
| `zero ssh` reconnect screen | maya's terminal host (`maya::run`, inline) | maya |

Each one has a model, a set of messages, `update` as the only place state changes, effects as values (`Cmd`), and timers and streams as subscriptions (`Sub`). Even the client's start-up is in the loop: it asks the terminal its questions, and the answers arrive as ordinary input, settled by `update` (`attach_settle`). Nothing blocks before the loop runs.

Why the client and server have hosts of their own rather than `maya::run`: the client passes a program's output to the terminal byte for byte and draws zero's UI at any row of a terminal it shares with that program, under a scroll region; the server is a daemon with no terminal at all. Both run the same jaal kernel through `maya::run_on`.

What stays outside the loop is one-shot command-line work with no interaction (`zero list`, `zero version`, the ssh copy step): plain output, then exit.

## Speed

The measured numbers against a plain shell, tmux and zellij, and how to run them yourself, are on [performance](performance.md). The hot path alone, from `tests/bench_path.cpp`:

- One client `update` for a key: **0.1 µs**; for its echo: **0.34 µs**.
- Keeping a tab's copy (toe): about **4 ns a byte**, a single thread. This bounds how fast a huge burst of output goes through zero, and it's what makes reattach, previews, search and reboot recovery possible.
- A key for a one-frame tab goes client → pty directly; its echo goes pty → server → client.
- Plain output reaches the terminal byte for byte. Only frames zero draws itself (the bar, the menu) are wrapped in synchronized-output brackets.
