---
title: What survives what
description: What happens to your windows on detach, crash, reboot and upgrade.
section: Guide
order: 85
---

# What survives what

![Terminals come and go; the zero server owns every window, tab and shell, and saves each window to a state file as it changes. Detach, close the terminal, lose ssh or upgrade: the same shells keep running. Server crash, kill -9 or reboot: every window, tab and folder comes back from the file, under its output, each with a new shell.](diagrams/survives.svg)

| What happens | Windows and tabs | Running programs | Output |
|---|---|---|---|
| Detach (<kbd>⌃B</kbd> <kbd>d</kbd>) | kept | keep running | kept |
| Close the terminal | kept | keep running | kept |
| ssh connection drops | kept | keep running | kept |
| Upgrade zero | kept | keep running (Windows: new shell, same folder) | kept |
| `zero restart-server` | kept | keep running (Windows: new shell, same folder) | kept |
| Server crash or `kill -9` | restored | new shell, same folder | restored |
| Reboot | restored | new shell, same folder | restored |
| `zero close name` | that window closed | ended | gone |
| `zero kill-server` | all closed | ended | gone |

## Detach and closing the terminal

![⌃B d leaves the tests running; zero list shows the window waiting; zero comes back to it, further along](../site/demos/survive.gif)

The server owns your shells, not the terminal. Detach or close the terminal and everything keeps running. `zero` brings you back.

## Crash, kill -9, reboot

zero saves your windows as they change, in `~/.local/state/zero/state` (`%LOCALAPPDATA%\zero\state` on Windows; readable only by you; `ZERO_STATE` moves it, empty turns it off). For each tab it keeps the name, folder, command, layout and its last 2000 lines.

When the server starts again, every window comes back. Each tab is a fresh shell in the same folder, under the output it had, with a dim line:

```
zero restarted · a new shell, same folder
```

If the server dies while you're attached, your terminal restarts it and you're in the same window again. Otherwise the next `zero` does it.

Running programs can't survive a reboot. Your place in them does.

## Upgrading

When a new zero meets a server of another version, the server hands everything over: the same process execs the new binary, keeping your shells (its children), their terminals and the socket. Attached terminals reconnect to the same window and tab.

`zero restart-server` does the same on purpose.

On Windows there is no `exec`, so a process can't become another binary and keep its children. There the server writes every window down, starts the new binary on them and ends: each tab comes back in its folder, under its output, with a new shell -- as after a reboot.

The hand-off format is frozen ([handoff.hpp](https://github.com/1ay1/zero/blob/main/include/zero/server/handoff.hpp)), so future versions can read it.

> **Note** A server from before 0.4 can't hand over, and says so. Use `zero kill-server`, which closes your windows, then run `zero`.

## Ending things on purpose

```sh
zero close work     # one window and all its tabs
zero kill-server    # every window, and the server
```

Closing a tab or a frame ends its shell, but never one you can still see somewhere else: a shell shown in another tab runs on there. When the shell is running something, zero asks first, and **Keep running** closes the tab (or **Hide it**, the frame) while the shell goes on, hidden. The bar counts hidden shells (`○ 1 hidden`); <kbd>⌃B</kbd> <kbd>b</kbd> shows them again. See [frames](frames.md#close).
