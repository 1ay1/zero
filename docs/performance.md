---
title: Performance
description: zero next to a plain shell, tmux and zellij: throughput and keystroke latency, measured, with the method.
section: Concepts
order: 110
---

# Performance

zero moves output about 4× faster than tmux, and answers a keystroke about 3.5× faster than zellij. Where it doesn't win, this page says so.

## Results

One machine (an Intel Core i5-12400F, Linux, otherwise idle), 64 MB of build-log output, 300 keystrokes, a 120×40 terminal. The median of five interleaved runs, so a busy moment hits every tool, not one. tmux 3.8, zellij 0.46.1.

| | time to print 64 MB | bytes that reach your terminal | keystroke echo, median | p99 |
|---|---:|---:|---:|---:|
| plain shell | 0.40 s | 64.6 MB | 44 µs | 173 µs |
| **zero** | **0.61 s** | **65.9 MB** | **81 µs** | **463 µs** |
| tmux | 2.65 s | 74.4 MB | 56 µs | 359 µs |
| zellij | 0.54 s | 0.4 MB | 287 µs | 947 µs |

Read the bytes column before the time column. zellij finishes the `cat` sooner because it sends your terminal only the last few screens of it (0.4 MB of 64). The rest never reaches your terminal, so there's nothing to scroll back to there. zero sends every byte, and all of it lands in your terminal's own scrollback, which is the point of zero. tmux sends it all too, but redrawn into its own screen, which is why it's 4× slower.

On keystrokes tmux is ahead by about 25 µs at the median, well under anything you can feel but measurable. Pinned to one or two cores, zero comes out ahead of tmux (about 73 µs against 80), so most of the difference is how the scheduler places zero's two processes. That's the next thing to work on.

## Where the time goes

`tools/latency.py` follows a keystroke through zero, stage by stage (zero's probes are compiled in and do nothing unless `ZERO_LAT_LOG` is set):

| µs after the key | what |
|---:|---|
| 16 | the client has the key |
| 19 | it's written to the shell's terminal ([direct input](how-it-works.md#direct-input)) |
| 58 | the shell has echoed it and the server reads the echo |
| 64 | the server sends it on |
| 75 | the client has it |
| 81 | your terminal has it |

zero's own work is a few microseconds per step. The rest is processes waking up.

Throughput used to be bound by the server, which keeps every tab's screen and history in a real terminal emulator ([toe](https://github.com/1ay1/toe)): about 4 ns a byte for this log, most of it in writing cells and scrolling. Now, for a tab of one pane whose terminals are all caught up, the server passes the bytes on first and a second thread folds them into the tab's screen meanwhile, so your terminal doesn't wait on the server's copy: a 64 MB `cat` is 5–12% faster, for about 40% more server CPU while it lasts. Anything that reads a screen (a resize, a preview, a pane, a terminal catching up) waits for that thread first. `ZERO_SYNC_PARSE=1` turns it off. The client's mirror of your terminal runs alongside, on another core.

## Why it's fast

- **Output goes through verbatim.** zero doesn't repaint your programs into its own screen. It forwards their bytes and draws its bar between them, so your terminal does the drawing, as it does without zero.
- **Direct input.** For a tab of one pane your keys go straight to the shell's terminal, not through the server. See [how it works](how-it-works.md#direct-input).
- **Zero-copy scrolling.** A scrolled line isn't copied: in toe the screen and its history share one ring of rows, and scrolling moves an index.
- **No work per key that can be avoided:** no allocation on the hot path, no memset of read buffers, and reads that stop at a short read instead of asking again.
- **Backpressure.** When a terminal falls behind, the server stops reading that tab's output, as a real terminal does, so memory doesn't balloon.

## Run it yourself

```sh
python3 tools/bench.py 64 --runs=5       # plain, zero, tmux, and zellij if it's installed
python3 tools/latency.py build/release/zero
```

Every tool runs isolated in a temporary directory, with its own socket and config, never your own zero, tmux or zellij. `ZELLIJ_BIN` points it at a zellij that isn't on your `PATH`. Run it on an idle machine: a busy one moves every number by tens of percent.
