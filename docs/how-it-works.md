---
title: How it works
description: Why zero's output reaches your terminal untouched, and how the pieces fit.
section: Concepts
order: 100
---

# How it works

zero is a server that owns your shells, and a thin client that shows one window in your terminal.

```
 your terminal                     zero server
 ┌──────────────┐   unix socket   ┌─────────────────────────┐
 │ zero client  │ <─────────────> │ window "work"           │
 │  bar + tab   │                 │   tab 1 ── pty ── zsh   │
 └──────────────┘                 │   tab 2 ── pty ── nvim  │
 ┌──────────────┐                 │ window "build"          │
 │ zero client  │ <─────────────> │   tab 1 ── pty ── make  │
 └──────────────┘                 └─────────────────────────┘
```

The socket is `$XDG_RUNTIME_DIR/zero/default.sock`. `ZERO_SOCKET` picks another path, which is another, separate zero.

## The core trick

tmux and zellij use your terminal as a canvas: they keep their own copy of each program's screen and repaint it into a box. That's why scrolling, selection and search become theirs.

zero doesn't. The program's output passes through to your terminal byte for byte. The client keeps a mirror of your outer terminal (on [toe](https://github.com/1ay1/toe)) so it always knows what your terminal shows. A scroll region keeps the bar out of the program's way.

```
 program ──> pty ──> server ──> client ──> your terminal
                       │                   (bytes as written)
                       └─ toe model of the tab
```

So native scrollback, reflow on resize, clickable links, kitty images, OSC 52 clipboard and OSC 133 prompt jumps work as they do in a bare terminal.

## Resync

The server still emulates every tab on toe. When you open a window or switch tabs, it rebuilds the tab in your terminal from that model: history streamed as ordinary lines into native scrollback, soft wraps kept so your terminal can reflow them, then the screen, cursor and modes.

## Layers

zero is built in strict layers:

```
 zero   policy: windows, tabs, the bar, the menu
  │
 maya   the real terminal zero draws on, and the view/layout library
  │
 jaal   the Elm-style runtime: model, update, Cmd, Sub, event loop
```

- **toe** is the terminal zero emulates: the VT parser, the screen model, painting a screen back to bytes, key and mouse encoding.
- **maya** owns the real terminal: raw mode and restoring it after a crash, placed rows, terminal modes, terminal replies.
- **jaal** runs the programs. Server and client are both `update(Model&, Msg) → Cmd` programs; effects are typed data a host performs.
- **zero** is policy only. It never names jaal directly; [tools/hierarchy.sh](https://github.com/1ay1/zero/blob/main/tools/hierarchy.sh) enforces it.

## Direct input

For a tab with one pane, the server hands the client the shell's terminal file descriptor. Your keys go straight to the shell: one hop instead of two.

Order is guaranteed. Direct input is granted only when nothing is queued, it ends before a tab switch or a split, and anything that doesn't fit goes through the server. `ZERO_NO_DIRECT=1` turns it off.

## Hand-off

When a new zero meets a server of another version, the server execs the new binary in the same process. Shells are its children, so they stay; their terminals and the socket stay open across the exec. The state moves in a frozen format ([handoff.hpp](https://github.com/1ay1/zero/blob/main/include/zero/server/handoff.hpp)). See [what survives what](survives.md#upgrading).

## More

- [Architecture](architecture.md): the Elm programs in detail
- [The inline mouse](inline-mouse.md): sharing the mouse with your terminal
