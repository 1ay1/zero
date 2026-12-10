<div align="center">

# ⚡ zero

**Terminal tabs that survive. Scrollback that stays yours.**

[Website](https://1ay1.github.io/zero/) · [Docs](https://1ay1.github.io/zero/docs/) · [Install](#install) · [Benchmarks](https://1ay1.github.io/zero/docs/performance/)

[![ci](https://github.com/1ay1/zero/actions/workflows/ci.yml/badge.svg)](https://github.com/1ay1/zero/actions/workflows/ci.yml)
[![release](https://img.shields.io/github/v/release/1ay1/zero?color=fe8019)](https://github.com/1ay1/zero/releases)
[![license: MIT](https://img.shields.io/badge/license-MIT-b8bb26)](LICENSE)

</div>

zero adds persistent tabs to your terminal. A **zero window** is a named workspace that groups tabs and running shells. Bare `zero` opens the most recently used window across terminals, or creates one if none exists. Use <kbd>⌃B</kbd> <kbd>s</kbd> to choose a different window. Unlike tmux and screen, zero doesn't repaint your programs into a box of its own: their output goes straight to your terminal, so the wheel, search, selection, links, images and reflow are your terminal's own.

<p align="center"><img src="site/demos/zero.gif" alt="zero under the prompt: tests run in tab 1, vim opens in tab 2, Ctrl+B b shows the tests live in a frame beside vim, Ctrl+B d detaches, zero list shows the window running, and zero comes back to it with the tests further along" width="820"></p>

<p align="center"><sub>Tests run in tab 1. Vim opens in tab 2, and <kbd>⌃B</kbd> <kbd>b</kbd> shows the tests, live, in a frame beside it. <kbd>⌃B</kbd> <kbd>d</kbd> leaves; <code>zero</code> returns to the most recently used window, with the tests further along. The bar is zero; everything above it is your terminal's own scrollback.</sub></p>

## Install

```sh
curl -fsSL https://raw.githubusercontent.com/1ay1/zero/main/install.sh | sh
```

One binary for Linux (x86_64, aarch64) and macOS (Apple Silicon, Intel) in `~/.local/bin`. No root, nothing else. The same line updates it, and **updating keeps your windows and the programs in them running**. Homebrew (`brew tap 1ay1/zero https://github.com/1ay1/zero && brew install 1ay1/zero/zero`), and packages for Debian/Ubuntu, Fedora/RHEL, openSUSE, Alpine, Arch (`yay -S zero-term-bin`) and Nix (`nix run github:1ay1/zero`): [install](https://1ay1.github.io/zero/docs/install/#with-your-package-manager).

**Windows, natively** (10 1809 or later; no WSL, no Cygwin), in PowerShell:

```powershell
irm https://raw.githubusercontent.com/1ay1/zero/main/install.ps1 | iex
```

Each shell is a ConPTY running PowerShell, cmd, Git Bash, WSL or anything else, and keeps running when you close Windows Terminal: a multiplexer for Windows' own shells. No admin needed: there's also a per-user `setup.exe` on every [release](https://github.com/1ay1/zero/releases/latest) and a Scoop bucket (`scoop bucket add zero https://github.com/1ay1/zero; scoop install zero/zero`). See [zero on Windows](https://1ay1.github.io/zero/docs/windows/).

```sh
zero            # the most recently used window, from any terminal
zero work       # the window called "work" (made if it isn't there)
zero ssh box    # the same, on another machine (zero installs itself there)
```

<kbd>⌃B</kbd> alone turns the bar into every key, clickable. <kbd>⌃B</kbd> <kbd>c</kbd> new tab · <kbd>⌃B</kbd> <kbd>s</kbd> every window · <kbd>⌃B</kbd> <kbd>|</kbd> split · <kbd>⌃B</kbd> <kbd>d</kbd> detach · <kbd>⌃B</kbd> <kbd>o</kbd> settings.

## Why zero

- **Your scrollback stays yours.** Inline by default: output lands in your terminal's own scrollback. No copy mode, no second scrollbar. Switching tabs writes a line saying where you went, so your history reads like a log.
- **It survives.** Close the terminal or lose the network: shells keep running. After a server crash or reboot, windows, tabs, frame layouts, folders and output return, but shells start fresh. Upgrades keep the same shells on Linux/macOS; Windows restarts them in their saved folders.
- **Mouse first, and every key too.** Click and drag tabs, middle-click to close, drag to select and copy (OSC 52, over ssh too), click links.
- **Frames when you need them.** A zero window owns tabs and shells; a tab contains one or more frames, and each frame shows a shell. Any frame can show any of the window's shells (<kbd>⌃B</kbd> <kbd>b</kbd>, each one previewed live), in as many frames as you like. Closing never loses a running shell by surprise: zero asks, and **Keep running** keeps it going, hidden. A split tab fills the terminal screen; back to one frame, it's inline again, and what it printed meanwhile is in your scrollback.
- **Over ssh.** `zero ssh host` installs zero there over the same connection, reconnects by itself when the network drops, and lists the remote windows next to yours.
- **Linux, macOS and Windows.** The same zero on all three, natively: ptys and termios on one side, ConPTY and the Windows console on the other, under one API ([maya](https://github.com/1ay1/maya) on [jaal](https://github.com/agentty-org/jaal)).
- **No config to write.** Every setting is in a menu and applies at once. 616 themes, previewed as you browse. Save the plain-text file from your editor and every running zero applies it.

## Windows, tabs, frames and shells

<p align="center"><img src="docs/diagrams/model.svg" alt="A zero window called work has three shells: tests, vim and server. Tab 1 has one frame showing tests; tab 2 has two frames, showing tests and vim. tests is live in both; server is in no frame, hidden and still running." width="760"></p>

A **zero window** is a named workspace, not a window of your terminal app. It owns tabs and shells. A tab contains one or more frames; each frame is a live view of a shell. One frame stays inline, several fill the terminal screen. [Frames](https://1ay1.github.io/zero/docs/frames/) explains the keys.

## See each part

Every one of these is a recording of the real zero; in the [docs](https://1ay1.github.io/zero/docs/) they play live, next to what they explain.

<table>
<tr>
<td width="50%"><img src="site/demos/tabs.gif" alt="Ctrl+B c opens a tab under the prompt; Ctrl+B p and n move between them"><br><b>Tabs</b> under your prompt: <kbd>⌃B</kbd> <kbd>c</kbd>, <kbd>⌃B</kbd> <kbd>p</kbd> / <kbd>n</kbd>.</td>
<td width="50%"><img src="site/demos/survive.gif" alt="Ctrl+B d leaves the tests running; zero comes back to them further along"><br><b>It survives.</b> <kbd>⌃B</kbd> <kbd>d</kbd>, then <code>zero</code>: further along.</td>
</tr>
<tr>
<td width="50%"><img src="site/demos/frames.gif" alt="Three frames, each titled with what it shows; Ctrl+B w labels frames 1–9, then a–z for direct focus; Ctrl+B z zooms one"><br><b>Frames</b> say what they show. <kbd>⌃B</kbd> <kbd>|</kbd> <kbd>-</kbd> split, <kbd>w</kbd> jumps, <kbd>z</kbd> zooms.</td>
<td width="50%"><img src="site/demos/shells.gif" alt="Ctrl+B b shows another tab's shell in this frame, Ctrl+B ] steps through shells, Ctrl+V shows one beside"><br><b>Any shell, any frame.</b> <kbd>⌃B</kbd> <kbd>b</kbd>, <kbd>⌃B</kbd> <kbd>]</kbd>.</td>
</tr>
<tr>
<td width="50%"><img src="site/demos/panel.gif" alt="Ctrl+B s: one panel with the tabs, a split tab's frames under it and the hidden shells, each previewed live"><br><b>The map:</b> tabs, frames, hidden shells, all live. <kbd>⌃B</kbd> <kbd>s</kbd>.</td>
<td width="50%"><img src="site/demos/find.gif" alt="Ctrl+B /: find a window, tab, action or setting by typing"><br><b>Find anything:</b> <kbd>⌃B</kbd> <kbd>/</kbd>.</td>
</tr>
<tr>
<td width="50%"><img src="site/demos/history.gif" alt="Ctrl+B h searches the tab's history; n and N jump between matches"><br><b>Search history:</b> <kbd>⌃B</kbd> <kbd>h</kbd>, then <kbd>n</kbd> / <kbd>N</kbd>.</td>
<td width="50%"><img src="site/demos/themes.gif" alt="Settings, then the theme gallery: each theme worn as the selection passes it"><br><b>616 themes</b>, worn as you browse: <kbd>⌃B</kbd> <kbd>o</kbd>.</td>
</tr>
</table>

## Fast

Medians of interleaved runs on an idle machine ([method](https://1ay1.github.io/zero/docs/performance/); `python3 tools/bench.py 64 --runs=5` runs it on yours):

| | `cat` 64 MB of build log | bytes to your terminal | keystroke echo |
|---|---:|---:|---:|
| plain shell | 0.40 s | 64.6 MB | 62 µs |
| **zero** | **0.44 s** | **64.6 MB** | **107 µs** |
| tmux 3.8 | 2.70 s | 74.4 MB | 109 µs |
| zellij 0.46 | 0.54 s | 0.4 MB | 287 µs |

zero moves output 6× faster than tmux, within about 10% of a plain shell, and answers a key as fast as tmux. zellij seems close on the `cat` only because it sends your terminal just the last screens of it; zero sends every line, into your scrollback. [Where the time goes](https://1ay1.github.io/zero/docs/performance/#where-the-time-goes).

## How it works

<p align="center"><img src="docs/diagrams/flow.svg" alt="Output goes from your shell through its pty, the zero server and the zero client to your terminal, byte for byte; the server keeps a copy of the tab; keys go straight to the shell's pty" width="760"></p>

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

[Quick start](https://1ay1.github.io/zero/docs/quick-start/) · [Windows and tabs](https://1ay1.github.io/zero/docs/windows-and-tabs/) · [Inline and fullscreen](https://1ay1.github.io/zero/docs/inline-and-fullscreen/) · [Frames](https://1ay1.github.io/zero/docs/frames/) · [Scrollback](https://1ay1.github.io/zero/docs/scrollback/) · [Mouse](https://1ay1.github.io/zero/docs/mouse/) · [ssh](https://1ay1.github.io/zero/docs/ssh/) · [What survives what](https://1ay1.github.io/zero/docs/survives/) · [Configuration](https://1ay1.github.io/zero/docs/configuration/) · [Reference](https://1ay1.github.io/zero/docs/reference/) · [FAQ](https://1ay1.github.io/zero/docs/faq/) · [Vision](VISION.md)

MIT © Ayush Bhat
