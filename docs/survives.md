---
title: What survives what
seo_title: What survives a detach, crash, reboot or upgrade in zero
description: "What zero keeps when you detach, close the terminal, lose the network, crash, reboot or upgrade: windows, tabs, frame layouts, output and running shells."
section: Guide
order: 85
---

# What survives what

![Terminals come and go; the zero server owns every window, tab and shell, and saves their layouts and output. Detach, close the terminal or lose ssh: the same shells keep running. Upgrades keep shells running on Linux and macOS; on Windows they restart fresh in their saved folders. After a crash, kill -9 or reboot, windows and frame layouts return with their output; each saved shell starts fresh in its saved folder.](diagrams/survives.svg)

| What happens | Zero windows and tabs | Running programs | Output |
|---|---|---|---|
| Detach (<kbd>⌃A</kbd> <kbd>d</kbd>) | kept | keep running | kept |
| Close the terminal | kept | keep running | kept |
| ssh connection drops | kept | keep running | kept |
| Upgrade zero | kept | same shells (Windows OS: fresh shells in saved folders) | kept |
| `zero restart-server` | kept | same shells (Windows OS: fresh shells in saved folders) | kept |
| Server crash or `kill -9` | restored | fresh shells in their saved folders | restored |
| Reboot | restored | fresh shells in their saved folders | restored |
| `zero close name` | that window closed | ended | gone |
| `zero kill-server` | all closed | ended | gone |

## Detach and closing the terminal

![⌃A d leaves the tests running; zero list shows the window waiting; zero comes back to it, further along](../site/demos/survive.gif)

The server owns your shells, not the terminal. Detach or close the terminal and everything keeps running. `zero` brings you back.

## Crash, kill -9, reboot

zero saves your windows as they change, in `~/.local/state/zero/state` (`%LOCALAPPDATA%\zero\state` on Windows; readable only by you; `ZERO_STATE` moves it, empty turns it off). It saves each shell's folder, command and last 2000 lines of output, plus each tab's name and frame layout.

When the server starts again, every window, tab and frame layout comes back. Each saved shell starts fresh in its saved folder, under its previous output, with a dim line:

```
zero restarted · a new shell, same folder
```

If the server dies while you're attached, your terminal restarts it and you're in the same window again. Otherwise the next `zero` does it.

The command starts over; its old output and working folder return, but its in-memory state does not.

A save zero can't read (a damaged file, or one written by a zero whose format this one doesn't know) is never written over: it is kept beside the new one as `state.unread`, and the server's log says so.

## Upgrading

When a new zero meets a server of another version, the server hands everything over: the same process execs the new binary, keeping your shells (its children), their terminals and the socket. Attached terminals reconnect to the same window and tab.

`zero restart-server` does the same on purpose.

On Windows there is no `exec`, so a process can't become another binary and keep its children. There the server writes every window down, starts the new binary and ends: tabs and frame layouts return, and each saved shell starts fresh in its folder, under its old output -- as after a reboot.

The hand-off format is frozen ([handoff.hpp](https://github.com/1ay1/zero/blob/main/include/zero/server/handoff.hpp)), so future versions can read it.

Since 0.7.1, each tab's output travels in toe's own compact cell format, which loads back without being parsed, so windows full of history come back in milliseconds. Next to it, each tab also carries its visible screen as plain terminal text. Going back to a zero older than 0.7.1 (or starting one on a newer zero's saved state) uses that text: every window, tab and shell comes back, but each tab only with what was on its screen, not the history above it.

> **Note** A server from before 0.4 can't hand over, and says so. Use `zero kill-server`, which closes your windows, then run `zero`.

## Ending things on purpose

```sh
zero close work     # one window and all its tabs
zero kill-server    # every window, and the server
```

Closing a frame ends its shell; closing a tab ends its shells. When something is running, zero asks first: **Close** or **Cancel**. See [frames](frames.md#close).
