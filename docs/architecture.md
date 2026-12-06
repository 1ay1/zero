---
title: Architecture
description: How zero is built: Elm-style programs on maya, on jaal.
section: Concepts
order: 105
---

# zero's architecture: Elm, on maya, on jaal

## The hierarchy

```
zero  ──►  maya  ──►  jaal
 app       view +      runtime
           runtime     (Elm kernel, effects, reactor)
           façade
```

zero names **maya** and nothing below it: the runtime comes through
`<maya/runtime.hpp>` (`maya::Cmd`, `maya::Sub`, `maya::pure_fx`,
`maya::run_on`, `maya::platform::*`), the build links `maya::runtime`,
`maya::maya` and `maya::app`. jaal is maya's implementation, never zero's
dependency. `tools/hierarchy.sh` checks it on every CI run; a `jaal::` or
`<jaal/...>` in zero's code fails the build.

## Everything interactive is an Elm program

| Program | Host | Draws with |
|---|---|---|
| `Client` (a window in your terminal) | zero's own host: stdin, the server socket, signals | maya elements, rasterised and placed at any row (inline, sharing the terminal with the program) |
| `Server` (windows, tabs, ptys) | zero's own host: the listening socket, clients, ptys | -- |
| `zero ssh` host picker | maya's terminal host (`maya::run`, inline) | maya |
| `zero ssh` reconnect screen | maya's terminal host (`maya::run`, inline) | maya |

Each is a Model, a Msg variant, `update` as the only place state changes,
effects as values (`Cmd`), timers and streams as `Sub`. The client's attach
is in the loop too: it asks the terminal its questions, and the answers
arrive as `Stdin`, settled by `update` (`attach_settle`) -- nothing blocks
before the loop runs.

Why the client and server have hosts of their own rather than
`maya::run`: the client passes a program's output to the terminal byte for
byte and draws zero's UI at an arbitrary row of a terminal it shares with
that program, under a scroll region; the server is a daemon with no
terminal at all. Both run the same jaal kernel through `maya::run_on`.

What remains outside the loop is one-shot CLI work with no interaction
(`zero ls`, `zero version`, the ssh copy step) -- plain output, then exit.

## Speed

Measured numbers against a plain shell, tmux and zellij, the method and how
to run it yourself: [performance](performance.md). From `tests/bench_path.cpp`
(the hot path alone):

- One client `update` for a key: **0.1 µs**; for its echo: **0.34 µs**.
- Server fold (the tab's emulator): ~300 MB/s; the pass filter ~1.9 GB/s;
  the client's mirror ~290 MB/s. Throughput is bounded by keeping a full
  terminal model per tab -- which is what makes reattach, previews, search
  and reboot recovery possible.
- A keystroke to a one-pane tab goes client → pty directly (direct input);
  its echo pty → server → client.
- Plain output goes to the terminal byte for byte; synchronized-output
  brackets wrap only frames zero draws into (the bar, the menu).
