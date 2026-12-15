---
title: zero vs tmux, zellij and screen
seo_title: zero vs tmux, zellij and screen: multiplexer comparison
description: zero vs tmux, zellij and screen: a factual comparison of terminal multiplexers on scrollback, mouse, copy mode, speed and ssh.
section: Concepts
order: 120
---

# zero, tmux, zellij and screen

All four keep programs running after you close the terminal. They differ in what they do to your terminal while you use them.

| | zero | tmux | zellij | screen |
|---|---|---|---|---|
| Your terminal's native scrollback | yes (inline) | no, own copy mode | no, own scroll mode | no, own copy mode |
| Mouse without config | yes | no (`set -g mouse on`) | yes | no |
| Runs inline under your prompt | yes | no | no | no |
| Zero windows restored after a server crash or reboot | yes, with tabs, frame layouts and output; shells restart in saved folders | no | partly (session resurrection) | no |
| Upgrade keeps running programs | yes (Linux/macOS; Windows restarts shells in saved folders) | no | no | no |
| Config reloads live on save | yes | no, `source-file` | yes | no |
| Runs natively on Windows | yes (ConPTY: PowerShell, cmd, WSL...) | no (WSL, Cygwin or MSYS2) | no | no (Cygwin) |
| `cat` of 64 MB ([measured](performance.md)) | 0.44 s, all of it to your terminal | 2.70 s | 0.54 s, 0.4 MB of it to your terminal | not measured |
| Keystroke echo, median ([measured](performance.md)) | 107 µs | 109 µs | 287 µs | not measured |

The tmux, zellij and screen columns are from their default behaviour as widely documented. Check their docs for your version.

## What zero fixes

- **Scrollback that works.** The wheel scrolls back in place, no mode. Output keeps coming, the lines you read stay put, typing or a click brings you back.
- **Mouse that works.** Click, hover, drag tabs, select and copy (straight to your clipboard, over ssh too), links, middle-click paste. A selection in a frame never runs into the next one.
- **No keys to memorise.** Everything is on the bar and in the menu. <kbd>⌃B</kbd> alone shows the keys as clickable chips, and <kbd>⌃B</kbd> <kbd>?</kbd> shows them all on one screen.
- **zero inside zero.** Over ssh the prefix goes to the inner zero; press it twice for the outer. No remapping.
- **It comes back.** Detach, close the terminal or lose the network: shells keep running. After a crash or reboot, windows, tabs, frame layouts, folders and output return, but shells start fresh.
- **No config file to write.** Every setting is in the UI.
- **Your terminal stays yours.** Your `$TERM`, true colour, the kitty keyboard protocol (better key handling in terminals that support it), images and hyperlinks reach it untouched.

## What zero doesn't do

- Running programs don't survive a reboot or server crash. Each saved shell starts fresh in its saved folder, with its old output restored.
- Prebuilt binaries: Linux (x86_64, aarch64), macOS (Apple Silicon, Intel) and Windows (x86_64). Other systems build from source. See [install](install.md).
- On Windows, `zero restart-server` brings every window back with fresh shells in their saved folders rather than the same programs (Windows has no `exec`). See [zero on Windows](windows.md).
- Frames side by side need the whole terminal screen, so a split tab fills it. See [inline and fullscreen](inline-and-fullscreen.md).
