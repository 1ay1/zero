---
title: zero
seo_title: zero — tmux alternative: persistent tabs, native scrollback
description: "zero is a tmux alternative: persistent terminal tabs and frames that keep your terminal's own scrollback, search and mouse. Linux, macOS, Windows, over ssh."
section: Start
order: 0
---

# zero

zero adds persistent tabs to your terminal. A **zero window** is a named workspace—not a window of your terminal app. It holds tabs and running shells; a split tab has frames that show those shells.

Bare `zero` opens the most recently used window, even when another terminal is showing it. If none exists, it creates one. Closing a terminal leaves programs running. A crash or reboot restores the windows, tabs, frame layouts, folders and output, but starts each shell fresh.

Unlike tmux and screen, zero doesn't repaint your programs into a box: their output goes straight to your terminal, so scrolling, search, selection, links and images stay native.

```sh
curl -fsSL https://raw.githubusercontent.com/1ay1/zero/main/install.sh | sh
zero
```

On Windows (natively: ConPTY, no WSL), in PowerShell:

```powershell
irm https://raw.githubusercontent.com/1ay1/zero/main/install.ps1 | iex
```

## Start

- [Install](install.md): one line, updating, building, removing
- [Windows OS](windows.md): zero on Windows, natively
- [Quick start](quick-start.md): the first five minutes

## Guide

- [Windows and tabs](windows-and-tabs.md): the bar, the menu, find
- [Inline and fullscreen](inline-and-fullscreen.md): the two modes
- [Frames](frames.md): split a tab; every frame runs its own shell
- [Scrollback](scrollback.md): native scrolling and zero's view
- [Mouse](mouse.md): clicks, selection, links
- [ssh](ssh.md): zero on other machines
- [What survives what](survives.md): detach, crash, reboot, upgrade
- [Configuration](configuration.md): settings, the file, colours
- [Reference](reference.md): every command, key and setting

## Concepts

- [How it works](how-it-works.md): output passes through untouched
- [Architecture](architecture.md): Elm programs on maya, on jaal
- [Performance](performance.md): measured against a plain shell, tmux and zellij
- [Comparison](compare.md): zero, tmux, zellij, screen

## Project

- [FAQ](faq.md): troubleshooting
- [Contributing](contributing.md): build, test, layout

## Design notes

How zero works around terminals' limits, for the curious and for terminal developers:

- [The inline mouse](inline-mouse.md): sharing the mouse with your terminal
- [Proposal: passive mouse tracking](proposal-passive-mouse.md): what terminals could add to make it simpler

zero is MIT licensed. Source: [github.com/1ay1/zero](https://github.com/1ay1/zero).
