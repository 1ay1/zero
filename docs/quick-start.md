---
title: Quick start
description: Your first five minutes with zero.
section: Start
order: 20
---

# Quick start

## Open or return to a window

```sh
zero
```

Bare `zero` opens the most recently used zero window, even if another terminal is showing it. If none exists, it creates one.

A zero window is a named workspace—not the window of your terminal app. It contains tabs, and each new tab starts a shell.

Splitting adds a frame, a view of a shell. At first, both frames show the same shell, not separate ones. See [Windows and tabs](windows-and-tabs.md) for the full model.

On a fresh run, the bar appears under your prompt and your terminal's scrollback still works. When you return later, zero restores the active tab; a split tab fills the terminal screen.

The very first time, zero also opens its help screen: every key, and what the mouse does. Press <kbd>esc</kbd> to close it. It won't open by itself again; <kbd>⌃B</kbd> <kbd>?</kbd> brings it back whenever you want.

## The prefix key

![⌃B alone turns the bar into the keys you can press next, as chips; ⌃B ? shows every key at once](../site/demos/keys.gif)

Press <kbd>⌃B</kbd> on its own. The bar turns into the keys you can press next, as chips you can click. Press a key or click a chip. Press <kbd>⌃B</kbd> twice to send it to the program.

You never need to learn the keys: everything is on the bar and in the menu.

## Tabs

![⌃B c opens a tab under your prompt; ⌃B p and ⌃B n move between them, each switch a dim line in your scrollback](../site/demos/tabs.gif)

- <kbd>⌃B</kbd> <kbd>c</kbd>, or click **＋** on the bar: a new tab with a new shell
- <kbd>⌃B</kbd> <kbd>n</kbd> / <kbd>p</kbd>, or click a tab: switch
- <kbd>⌃B</kbd> <kbd>1</kbd>–<kbd>9</kbd>: go to that tab
- <kbd>⌃B</kbd> <kbd>x</kbd>, or hover a tab and click ✕: close it. If something is running in it, the bar asks first, and <kbd>k</kbd> **Keep running** closes the tab but keeps the program going, hidden (<kbd>⌃B</kbd> <kbd>b</kbd> brings it back)

## Leave and come back

![⌃B d leaves the tests running; zero list shows the window waiting; zero comes back to it, further along](../site/demos/survive.gif)

<kbd>⌃B</kbd> <kbd>d</kbd> detaches. So does closing the terminal. The window keeps running.

```sh
zero          # the most recently used window, from any terminal
zero ls       # every window and its tabs
```

## The same window in two terminals

Bare `zero` opens the most recently used window in either terminal. To choose the same workspace explicitly in both:

```sh
zero work     # in both terminals
```

## Split a tab

![⌃B | and ⌃B - split a tab into frames and fill the terminal screen; ⌃B z zooms one; ⌃B x closes frames until one is left, inline again](../site/demos/split.gif)

- <kbd>⌃B</kbd> <kbd>|</kbd>: a frame to the right
- <kbd>⌃B</kbd> <kbd>-</kbd>: a frame below

Click a frame to type in it. A split tab fills your terminal screen until it's back to one frame. Both frames initially show the same shell; press <kbd>⌃B</kbd> <kbd>q</kbd> in the new frame to start a separate shell.

A frame can show any of the window's shells, too: <kbd>⌃B</kbd> <kbd>b</kbd>, pick one, <kbd>⌃V</kbd> -- tab 2's build, live, next to your editor. See [frames](frames.md).

## Another machine

```sh
ssh box
zero
```

zero runs on `box` like it does here, so its windows live on `box` and survive a dropped connection. See [ssh](ssh.md).

## Next

- [Windows and tabs](windows-and-tabs.md)
- [Settings](configuration.md): <kbd>⌃B</kbd> <kbd>o</kbd>
- [Every key and command](reference.md)
