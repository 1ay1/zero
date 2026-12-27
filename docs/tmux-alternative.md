---
title: Coming from tmux
seo_title: A tmux alternative with native scrollback and no copy mode
description: Using zero after tmux: the same keys after the prefix, the same detach and reattach, but your terminal's own scrollback, mouse and search keep working. Keys side by side.
section: Concepts
order: 110
---

# Coming from tmux

zero is for people who like what tmux does (shells that outlive the terminal, tabs, splits, ssh) and don't like what it does to the terminal while it does it. Most of its keys are tmux's, after a prefix of <kbd>⌃A</kbd> (screen's) instead of <kbd>⌃B</kbd>. To keep <kbd>⌃B</kbd>, choose it in Settings, or put `prefix b` under `general` in `zero.vibe`.

## What changes

- **No copy mode.** tmux repaints your programs into a screen of its own, so scrolling back, searching and selecting are tmux's job and need copy mode. zero sends your programs' output straight to your terminal, so the wheel, the scrollbar, search, selection, links and images are your terminal's own. See [scrollback](scrollback.md).
- **The mouse works without configuration.** Click and drag tabs, select and copy (to your clipboard, over ssh too), middle-click to close, click links. See [mouse](mouse.md).
- **It runs inline.** zero sits under your prompt instead of taking over the screen, until you split a tab into frames. See [inline and fullscreen](inline-and-fullscreen.md).
- **No config file to write.** Every setting is in a menu (<kbd>⌃A</kbd> <kbd>o</kbd>) and applies at once. See [configuration](configuration.md).
- **Windows natively.** One `zero.exe` runs PowerShell, cmd, Git Bash and WSL with no WSL or Cygwin in between. See [zero on Windows](windows.md).

## Keys side by side

tmux's defaults on the left, zero's on the right. <kbd>⌃A</kbd> alone turns zero's bar into every key, as clickable chips, and <kbd>⌃A</kbd> <kbd>?</kbd> lists them all.

| Do this | tmux | zero |
|---|---|---|
| New tab | <kbd>⌃B</kbd> <kbd>c</kbd> | <kbd>⌃A</kbd> <kbd>c</kbd> |
| Previous or next tab | <kbd>⌃B</kbd> <kbd>p</kbd> / <kbd>n</kbd> | <kbd>⌃A</kbd> <kbd>p</kbd> / <kbd>n</kbd> |
| Split into frames | <kbd>⌃B</kbd> <kbd>%</kbd> / <kbd>"</kbd> | <kbd>⌃A</kbd> <kbd>\|</kbd> / <kbd>-</kbd> |
| Zoom a frame | <kbd>⌃B</kbd> <kbd>z</kbd> | <kbd>⌃A</kbd> <kbd>z</kbd> |
| Close a frame | <kbd>⌃B</kbd> <kbd>x</kbd> | <kbd>⌃A</kbd> <kbd>x</kbd> |
| Detach | <kbd>⌃B</kbd> <kbd>d</kbd> | <kbd>⌃A</kbd> <kbd>d</kbd> |
| Choose another session or window | <kbd>⌃B</kbd> <kbd>s</kbd> | <kbd>⌃A</kbd> <kbd>s</kbd> |
| Reattach | `tmux attach` | `zero` |
| Name a session or window | `tmux new -s work` | `zero work` |
| Search the scrollback | <kbd>⌃B</kbd> <kbd>[</kbd>, then search | your terminal's own search, or <kbd>⌃A</kbd> <kbd>h</kbd> |
| Settings | edit `~/.tmux.conf` | <kbd>⌃A</kbd> <kbd>o</kbd> |

A zero *window* is what tmux calls a session: a named workspace that holds tabs, and a tab holds one or more frames. See [windows and tabs](windows-and-tabs.md) and [frames](frames.md).

## Over ssh

`ssh -t box zero`, or `ssh box` and then `zero`: the windows live on `box` and outlast the connection. A zero inside zero gets the prefix; press it twice for the outer one, with no remapping. See [ssh](ssh.md).

## Is it as fast?

On the measured 64 MB `cat`, zero is about six times faster than tmux and within about 10% of a plain shell, and a keystroke echoes as fast as in tmux. [Performance](performance.md) has the method and says where zero doesn't win.

## Trying it

```sh
curl -fsSL https://raw.githubusercontent.com/1ay1/zero/main/install.sh | sh
zero
```

It installs one binary in `~/.local/bin`, with no root, and it doesn't touch your tmux. [Install](install.md) covers Homebrew, the Linux packages, Nix, Windows and Scoop. For a full comparison with tmux, zellij and screen, see [zero vs tmux, zellij and screen](compare.md).
