---
title: How it works
seo_title: How zero works: output reaches your terminal untouched
description: Why zero's output reaches your terminal untouched: a server owns your shells, a client mirrors your terminal, and a thin bar sits on top. How the pieces fit.
section: Concepts
order: 100
---

# How it works

zero has two parts:

- **The server** runs in the background. It owns your shells, and every window and tab they live in. It keeps running when you close your terminal.
- **The client** is what you see when you type `zero`. It shows one zero window (your workspace) in your terminal: its active tab and the bar.

![Each terminal runs a zero client that shows one zero window. Clients talk over a unix socket to one zero server, which owns every window, tab, pty and shell.](diagrams/overview.svg)

Close the terminal and only the client goes away. Run `zero` again in any terminal, and the new client shows the most recently used window and its active tab—even if another terminal is already showing it. Use <kbd>⌃B</kbd> <kbd>s</kbd> to open the map and switch to another window.

The client and server talk over a unix socket, `$XDG_RUNTIME_DIR/zero/default.sock`. Setting `ZERO_SOCKET` to another path gives you a second, completely separate zero.

## Your terminal stays your terminal

tmux and zellij use your terminal as a canvas: they keep their own copy of each program's screen and paint it into a box. That's why scrolling, selecting and searching become theirs, with their own keys.

zero passes a program's output to your terminal **byte for byte**. Your terminal draws it, so it's your terminal that scrolls, searches, selects, reflows on resize, shows images and opens links. zero only draws its bar, in the gaps, and keeps a scroll region so the program never writes over it.

![Output goes from the program through its pty, the zero server and the zero client to your terminal, byte for byte. The server also keeps its own copy of the tab. Keys go from your terminal straight to the shell's pty.](diagrams/flow.svg)

The client also keeps a copy of what your terminal shows (on [toe](https://github.com/1ay1/toe), the terminal zero emulates), so it always knows where the program left the cursor and where the bar can go.

## Switching tabs and coming back

The server keeps a full copy of every tab's screen and history, also on toe. That copy is what makes the rest possible:

- **Switching to a tab** adds what you haven't seen of it to your terminal, as ordinary lines in your real scrollback, then its screen.
- **Coming back** (`zero` after closing a terminal) opens the globally most recently used window and its active tab.
- **Previews** in the window list (<kbd>⌃B</kbd> <kbd>s</kbd>) are drawn from it, live.

Long lines stay one line, so your terminal can still reflow them when you resize it.

## Keys take one hop

For a tab with one frame, the server hands the client the shell's terminal. Your keys go straight to the shell, not through the server, so typing in zero is as fast as typing without it.

Order is guaranteed: this is only used when nothing is waiting to be sent, it stops before a tab switch or a split, and anything else goes through the server as usual. `ZERO_NO_DIRECT=1` turns it off.

## Upgrading without losing anything

When a new version of zero meets an older server, the server replaces itself with the new program in the same process. Your shells are its children, so they keep running, and their terminals and the socket stay open. The windows' state crosses over in a fixed format ([handoff.hpp](https://github.com/1ay1/zero/blob/main/include/zero/server/handoff.hpp)). See [what survives what](survives.md#upgrading).

## More

- [Architecture](architecture.md): the layers, and the programs inside zero
- [Performance](performance.md): the numbers, and how to measure them
- [The inline mouse](inline-mouse.md): sharing the mouse with your terminal
