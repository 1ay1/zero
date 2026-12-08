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

One binary for Linux (x86_64, aarch64) and macOS (Apple Silicon, Intel) in `~/.local/bin`. No root, nothing else. The same line updates it, and **updating keeps your windows and the programs in them running**. Homebrew (`brew tap 1ay1/zero https://github.com/1ay1/zero && brew install 1ay1/zero/zero`), and packages for Debian/Ubuntu, Fedora/RHEL, openSUSE, Alpine, Arch (`yay -S zero-term-bin`) and Nix (`nix run github:1ay1/zero`): [install](https://1ay1.github.io/zero/docs/install/#with-your-package-manager).

**Windows, natively** (10 1809 or later; no WSL, no Cygwin), in PowerShell:

```powershell
irm https://raw.githubusercontent.com/1ay1/zero/main/install.ps1 | iex
```

Each tab is a ConPTY running PowerShell, cmd, Git Bash, WSL or anything else, and it keeps running when you close Windows Terminal: a multiplexer for Windows' own shells. No admin needed: there's also a per-user `setup.exe` on every [release](https://github.com/1ay1/zero/releases/latest) and a Scoop bucket (`scoop bucket add zero https://github.com/1ay1/zero; scoop install zero/zero`). See [zero on Windows](https://1ay1.github.io/zero/docs/windows/).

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
<td width="50%"><img src="site/demos/panes.gif" alt="a tab split into vim, a build and a shell, then one pane zoomed"><br><b>Frames when you want them.</b> <kbd>⌃B</kbd> <kbd>|</kbd> <kbd>⌃B</kbd> <kbd>-</kbd> split, <kbd>⌃B</kbd> <kbd>b</kbd> shows any of the window's shells in a frame, <kbd>⌃B</kbd> <kbd>z</kbd> zooms.</td>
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
- **Frames when you need them.** A window has shells; a tab shows them in frames -- one, inline, or several side by side. Any frame can show any of the window's shells (<kbd>⌃B</kbd> <kbd>b</kbd>), live, in as many tabs as you like. A split tab takes the whole window; back to one frame, it's inline again, and what it printed meanwhile is in your scrollback.
- **Over ssh.** `zero ssh host` installs zero there over the same connection, reconnects by itself when the network drops, and lists the remote windows next to yours.
- **Linux, macOS and Windows.** The same zero on all three, natively: ptys and termios on one side, ConPTY and the Windows console on the other, under one API ([maya](https://github.com/1ay1/maya) on [jaal](https://github.com/agentty-org/jaal)).
- **No config to write.** Every setting is in a menu and applies at once. 616 themes, previewed as you browse. Save the plain-text file from your editor and every running zero applies it.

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
