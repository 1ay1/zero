---
title: Performance
seo_title: zero benchmarks: throughput and latency vs tmux, zellij
description: "zero next to a plain shell, tmux and zellij: cat throughput and keystroke latency, measured with a method you can run yourself, and where zero does not win."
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

## Coming back

`zero` shows its bar in about 3 ms with a server up, and about 5 ms when it has to start one. After `zero restart-server` (an upgrade) with 20 windows of 3000 lines each and two terminals open, typing works again in both after about 40 ms. That covers the hand-off, the new server, and each terminal reconnecting:

- **Screens travel as toe's own cells, packed,** not as terminal escape codes. A pack is each row's text with its colours and links inline, smaller than the escape codes, and it loads straight into the terminal's history and grid with no parsing: about twice as fast both ways (10,000 lines pack in 2 ms and load in 3 ms; painting and parsing took 4.5 and 5). Rows are self-contained, so each history row is packed once, as it scrolls in, and a save or a hand-off just puts the packed rows together: building the hand-off for 30 windows of 5000 lines takes about 8 ms.
- **A tab's history is put back when something first looks at it,** or a moment later in the background: a terminal showing it, its shell printing, a save. The server answers before it has read a line of history, however much there is.
- **Only the windows a terminal is coming back to wait for it.** Their shells' output is held so nothing shows half-drawn, and each window goes on the moment its terminal is back. Every other window's shells never stop.
- **The hand-off starts the moment the last terminal is ready,** not on the server's next tick.

After a crash or a reboot, the state file brings each tab back from its pack the same way, and each tab needs a new shell. Only the window you used last gets its shells at once; the others start a couple at a time in the background, and any window you open starts first. With 20 windows, `zero` is back in about 20 ms. An older zero can still read what a newer one writes: next to each pack is the tab's screen as text, which is what it brings back.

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
python3 tools/startup.py build/release/zero
python3 tools/restore_bench.py build/release/zero 20 3000   # windows, lines each
python3 tools/fullscreen_bench.py --runs=5   # fullscreen beside tmux: the wheel, floods, frames
python3 tools/shared_bench.py                # one tab on two terminals of different sizes, beside tmux
```

Every tool runs in a temporary directory with its own socket and settings, never your own zero, tmux or zellij. `ZELLIJ_BIN` points it at a zellij that isn't on your `PATH`. Run it on an idle machine: a busy one moves every number by tens of percent.
