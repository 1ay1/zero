---
title: Performance
description: zero next to a plain shell, tmux and zellij: throughput and keystroke latency, measured, with the method.
section: Concepts
order: 110
---

# Performance

zero moves output about 6× faster than tmux, within about 10% of a plain shell, and answers a keystroke as fast as tmux. Where it doesn't win, this page says so.

## Results

One machine (an Intel Core i5-12400F, Linux, otherwise idle), 64 MB of build-log output, a 120×40 terminal, tmux 3.8, zellij 0.46.1. The tools take turns, run after run, so a busy moment hits all of them rather than one; the numbers are the medians.

| | time to print 64 MB | bytes that reach your terminal | keystroke echo, median | p99 |
|---|---:|---:|---:|---:|
| plain shell | 0.40 s | 64.6 MB | 62 µs | 265 µs |
| **zero** | **0.44 s** | **64.6 MB** | **107 µs** | **556 µs** |
| tmux | 2.70 s | 74.4 MB | 109 µs | 614 µs |
| zellij | 0.54 s | 0.4 MB | 287 µs | 947 µs |

**Read the bytes column before the time column.** zellij finishes the `cat` early because it sends your terminal only the last few screens of it: 0.4 MB of 64. The rest never reaches your terminal, so there's nothing to scroll back to. zero sends every byte, and all of it lands in your terminal's own scrollback, which is the point of zero. tmux sends it all too, but redrawn into its own screen, which is why it takes about 6× longer.

**On keystrokes**, zero and tmux are level (107 against 109 µs at the median) and zero's slow cases are a little faster. Both trail a plain shell by about 45 µs. That gap is the time it takes zero's extra process to wake up, not work zero does: see below.

## Where the time goes

`tools/latency.py` follows a keystroke through zero, step by step:

| µs after you press the key | what has happened |
|---:|---|
| 22 | zero's client has the key |
| 25 | it's written straight to the shell ([keys take one hop](how-it-works.md#keys-take-one-hop)) |
| 75 | the shell has echoed it, and zero's server has read the echo |
| 86 | the server sends it on |
| 105 | the client has it |
| 115 | your terminal has it |

zero's own work is a few microseconds per step. The rest is the shell, the server and the client each waking up in turn. (This measuring run is slower than the table above because it logs every step.)

For big bursts of output, the limit is the server keeping its own copy of every tab, which is what lets you come back to a window, preview tabs and search them. That copy costs about 4 ns a byte.

## Why it's fast

- **Output goes through as it is.** zero doesn't repaint your programs into a screen of its own. It passes their output on and draws its bar in between, so your terminal does the drawing, exactly as it would without zero.
- **Keys skip the server.** For a tab with one frame, your keys go straight to the shell.
- **Scrolling copies nothing.** A line that scrolls into history isn't moved; zero just moves its marker of where the screen starts.
- **A slow terminal can't flood zero.** When your terminal falls behind, zero stops reading that tab's output until it catches up, as a terminal itself would, so memory stays flat.

The details are in [architecture](architecture.md#speed).

## Run it yourself

```sh
python3 tools/bench.py 64 --runs=5       # plain shell, zero, tmux, and zellij if it's installed
python3 tools/latency.py build/release/zero
```

Every tool runs in a temporary directory with its own socket and settings, never your own zero, tmux or zellij. `ZELLIJ_BIN` points it at a zellij that isn't on your `PATH`. Run it on an idle machine: a busy one moves every number by tens of percent.
