<div align="center">

# ⚡ zero

**Terminal tabs that survive. Scrollback that stays yours.**

[Website](https://1ay1.github.io/zero/) · [Docs](https://1ay1.github.io/zero/docs/) · [Install](#install) · [Benchmarks](https://1ay1.github.io/zero/docs/performance/)

[![ci](https://github.com/1ay1/zero/actions/workflows/ci.yml/badge.svg)](https://github.com/1ay1/zero/actions/workflows/ci.yml)
[![release](https://img.shields.io/github/v/release/1ay1/zero?color=fe8019)](https://github.com/1ay1/zero/releases)
[![license: MIT](https://img.shields.io/badge/license-MIT-b8bb26)](LICENSE)

</div>

zero gives your terminal tabs, like a browser's, and keeps them running when you close it. Unlike tmux and screen it doesn't repaint your programs into a box of its own: their output goes straight to your terminal, so the wheel, search, selection, links, images and reflow are your terminal's own.

<p align="center"><img src="site/demos/help.gif" alt="zero's help screen: the ZERO logo with light passing over it, then every key" width="820"></p>

<p align="center"><img src="site/demos/tabs.gif" alt="zero: tabs under your prompt, opened with Ctrl+B c and switched with Ctrl+B p / n" width="820"></p>

That last line is zero. Everything above it is your shell, in your terminal's scrollback.

## Install

```sh
curl -fsSL https://raw.githubusercontent.com/1ay1/zero/main/install.sh | sh
```

One static binary for Linux (x86_64, aarch64) in `~/.local/bin`. No root, nothing else. The same line updates it, and **updating keeps your windows and the programs in them running**. macOS builds from source: [install](https://1ay1.github.io/zero/docs/install/).

```sh
zero            # a window here: the one you left, or a new one
zero work       # the window called "work" (made if it isn't there)
zero ssh box    # the same, on another machine (zero installs itself there)
```

<kbd>⌃B</kbd> alone turns the bar into every key, clickable. <kbd>⌃B</kbd> <kbd>c</kbd> new tab · <kbd>⌃B</kbd> <kbd>s</kbd> every window · <kbd>⌃B</kbd> <kbd>|</kbd> split · <kbd>⌃B</kbd> <kbd>d</kbd> detach · <kbd>⌃B</kbd> <kbd>o</kbd> settings.

## Why zero

<table>
<tr>
<td width="50%"><img src="site/demos/survive.gif" alt="detach with Ctrl+B d; the test run keeps going; zero brings it back"><br><b>It survives.</b> <kbd>⌃B</kbd> <kbd>d</kbd>, close the terminal or lose ssh: the program keeps running, and <code>zero</code> brings it back.</td>
<td width="50%"><img src="site/demos/panes.gif" alt="a tab split into vim, a build and a shell, then one pane zoomed"><br><b>Panes when you want them.</b> <kbd>⌃B</kbd> <kbd>|</kbd> <kbd>⌃B</kbd> <kbd>-</kbd> split, <kbd>⌃B</kbd> <kbd>z</kbd> zooms.</td>
</tr>
<tr>
<td width="50%"><img src="site/demos/windows.gif" alt="Ctrl+B s: every window and tab, previewed live"><br><b>Every window, one key away.</b> <kbd>⌃B</kbd> <kbd>s</kbd>, previewed live as you move.</td>
<td width="50%"><img src="site/demos/themes.gif" alt="the theme gallery recolouring zero as the selection moves"><br><b>616 themes</b>, worn as you browse them. <kbd>⌃B</kbd> <kbd>o</kbd>.</td>
</tr>
</table>

<sub>These are recordings of the real zero, as <a href="https://github.com/1ay1/maya">maya</a> cell frames painted to GIF (<code>tools/demos.sh</code>); on <a href="https://1ay1.github.io/zero/">the website</a> they play as live cells.</sub>

- **Your scrollback stays yours.** Inline by default: output lands in your terminal's own scrollback. No copy mode, no second scrollbar. Switching tabs writes a line saying where you went, so your history reads like a log.
- **It survives.** Close the terminal, lose the network: tabs keep running. The server crashes or the machine reboots: every window comes back in its folder, under its output. Upgrade zero: the same shells keep running.
- **Mouse first, and every key too.** Click and drag tabs, middle-click to close, drag to select and copy (OSC 52, over ssh too), click links.
- **Panes when you need them.** A split tab takes the whole window; back to one pane, it's inline again, and what it printed meanwhile is in your scrollback.
- **Over ssh.** `zero ssh host` installs zero there over the same connection, reconnects by itself when the network drops, and lists the remote windows next to yours.
- **No config to write.** Every setting is in a menu and applies at once. 616 themes, previewed as you browse. Save the plain-text file from your editor and every running zero applies it.

## Fast

Median of five runs on an idle machine ([method](https://1ay1.github.io/zero/docs/performance/), `python3 tools/bench.py 64 --runs=5` to run it yourself):

| | `cat` 64 MB of build log | bytes to your terminal | keystroke echo |
|---|---:|---:|---:|
| plain shell | 0.40 s | 64.6 MB | 44 µs |
| **zero** | **0.61 s** | **65.9 MB** | **81 µs** |
| tmux 3.8 | 2.65 s | 74.4 MB | 56 µs |
| zellij 0.46 | 0.54 s | 0.4 MB | 287 µs |

zero is 4× faster than tmux at moving output and 3.5× faster than zellij at answering a key. zellij finishes the `cat` first by sending your terminal only the last screens of it; zero sends every line, into your scrollback. tmux is ahead on echo by a few tens of microseconds; [where the time goes](https://1ay1.github.io/zero/docs/performance/#where-the-time-goes).

## How it works

```
 your terminal ◀── output, verbatim ──┐
   (scrollback, search,               │
    selection, images)          zero client ──── tab bar, menus,
        │ keys                        │          drawn between the program's bytes
        └──────────────▶──────────────┤
                                      │ unix socket
                                 zero server ──── every tab's screen and history
                                      │
                                  your shells
```

The client mirrors your terminal in a real terminal emulator ([toe](https://github.com/1ay1/toe)), so after drawing its bar it can put the cursor, colours and modes back exactly where your program left them. Everything you see of zero itself is laid out with [maya](https://github.com/1ay1/maya), on an Elm-style runtime ([jaal](https://github.com/agentty-org/jaal)): **zero → maya → jaal**, strictly. More in [how it works](https://1ay1.github.io/zero/docs/how-it-works/) and [architecture](docs/architecture.md).

## Build

GCC 16 or newer (C++26 static reflection), CMake, Ninja.

```sh
git clone --recursive https://github.com/1ay1/zero && cd zero
cmake --preset release && cmake --build --preset release
./build/release/zero
```

Tests: `ctest --preset release`. The end-to-end suite drives the real binary in a pty with its own socket, so it never touches your zero. [Contributing](https://1ay1.github.io/zero/docs/contributing/).

## Docs

[Quick start](https://1ay1.github.io/zero/docs/quick-start/) · [Windows and tabs](https://1ay1.github.io/zero/docs/windows-and-tabs/) · [Inline and fullscreen](https://1ay1.github.io/zero/docs/inline-and-fullscreen/) · [Panes](https://1ay1.github.io/zero/docs/panes/) · [Scrollback](https://1ay1.github.io/zero/docs/scrollback/) · [Mouse](https://1ay1.github.io/zero/docs/mouse/) · [ssh](https://1ay1.github.io/zero/docs/ssh/) · [What survives what](https://1ay1.github.io/zero/docs/survives/) · [Configuration](https://1ay1.github.io/zero/docs/configuration/) · [Reference](https://1ay1.github.io/zero/docs/reference/) · [FAQ](https://1ay1.github.io/zero/docs/faq/) · [Vision](VISION.md)

MIT © Ayush Bhat
