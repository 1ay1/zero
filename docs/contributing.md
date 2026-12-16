---
title: Contributing
seo_title: Contributing to zero: build, test and benchmark
description: Build zero with GCC 16 and CMake, run its end-to-end tests and benchmarks, and find your way around the code before you send a change.
section: Project
order: 140
---

# Contributing

## Build

You need GCC 16 or newer (C++26 reflection, `-freflection`).

```sh
git clone https://github.com/1ay1/zero
cd zero
git submodule update --init --recursive
cmake --preset release && cmake --build --preset release
```

## Test

```sh
ctest --preset release
```

- **zero_tests**: unit tests, in `tests/*_test.cpp`.
- **zero_e2e** ([tests/e2e.cpp](https://github.com/1ay1/zero/blob/main/tests/e2e.cpp)): Linux and macOS. Runs the real binary in ptys with its own `ZERO_SOCKET`, HOME and working folder, so it never touches your windows or the source tree. It sends raw mouse reports too: clicks, drags with lost releases, selection, links, scrolling. Links go to a fake opener, so it never starts a browser. Each section has a 45 s limit and a hang names its section. `ZERO_E2E_ONLY=a|b` runs the sections whose names contain any of those; `ZERO_E2E_TIMES=1` prints how long each took.
- [tests/snapshot_test.cpp](https://github.com/1ay1/zero/blob/main/tests/snapshot_test.cpp) checks resync: render terminal A, fold the result into a fresh terminal B, compare cell for cell.

## Tools

- `tools/hierarchy.sh`: checks the layering rule.
- `tools/kitty-check.sh`: zero in a real kitty on a virtual display (Xvfb, so nothing near your screen), judged by the pixels it drew: a picture in a split frame, a panel taking it away, a family emoji as wide as two letters. Needs Xvfb, kitty, ImageMagick and python3 with PIL.
- `tools/bench.py`: throughput and echo latency against a plain shell and tmux; `tools/latency.py` follows one keystroke; `tools/startup.py` times showing the bar, cold and warm; `tools/restore_bench.py` times coming back after the server goes (killed, or `restart-server` with terminals open) with windows full of history. See [performance](performance.md).
- `tools/smoke.py`: a smoke test of the built binary.
- `tools/profile.sh`: profiling.
- `tools/zero_shot.cpp`: a screen of the real zero, in its own pty, as HTML for the site, or as text (`ZERO_SHOT_TEXT=1`, with `snap <label>` mid-script) to review a flow.
- `tools/demos.sh`: records the demos (`site/casts/*.script`) into the README's GIFs.

## Layout

- `include/zero/`: headers. `commands.hpp` declares the commands, `client/keys.hpp` the keys; the help and [reference](reference.md) are generated from them.
- `src/main.cpp`: the command line.
- `src/server/`: the server.
- `src/client/`: the client, settings.
- `src/ui/`: the UI, on maya.
- `tests/`, `tools/`.

## The layering rule

zero → maya → jaal, strictly. zero is policy and never names jaal. toe is the emulated terminal. See [how it works](architecture.md#the-layers) and [architecture](architecture.md).

## Before a pull request

Read [VISION.md](https://github.com/1ay1/zero/blob/main/VISION.md). New features answer: which part of the promise does this serve, and which law could it break? A bug that breaks a law comes before features.

## Commits

Plain English subject lines that say what changed.
