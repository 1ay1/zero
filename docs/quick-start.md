---
title: Quick start
description: Your first five minutes with zero.
section: Start
order: 20
---

# Quick start

## Open a window

```sh
zero
```

A tab bar appears right under your prompt. Everything above it is still there, and your terminal's scrollback still works. You're in a shell, inside a zero **window**, in its first **tab**.

The very first time, zero also opens its help screen: every key, and what the mouse does. Press <kbd>esc</kbd> to close it. It won't open by itself again; <kbd>⌃B</kbd> <kbd>?</kbd> brings it back whenever you want.

## The prefix key

![⌃B alone turns the bar into the keys you can press next, as chips; ⌃B ? shows every key at once](../site/demos/keys.gif)

Press <kbd>⌃B</kbd> on its own. The bar turns into the keys you can press next, as chips you can click. Press a key or click a chip. Press <kbd>⌃B</kbd> twice to send it to the program.

You never need to learn the keys: everything is on the bar and in the menu.

## Tabs

![⌃B c opens a tab under your prompt; ⌃B p and ⌃B n move between them, each switch a dim line in your scrollback](../site/demos/tabs.gif)

- <kbd>⌃B</kbd> <kbd>c</kbd>, or click **＋** on the bar: a new tab
- <kbd>⌃B</kbd> <kbd>n</kbd> / <kbd>p</kbd>, or click a tab: switch
- <kbd>⌃B</kbd> <kbd>1</kbd>–<kbd>9</kbd>: go to that tab
- <kbd>⌃B</kbd> <kbd>x</kbd>, or hover a tab and click ✕: close it. If something is running in it, the bar asks first, and <kbd>k</kbd> **Keep running** closes the tab but keeps the program going, hidden (<kbd>⌃B</kbd> <kbd>b</kbd> brings it back)

## Leave and come back

![⌃B d leaves the tests running; zero list shows the window waiting; zero comes back to it, further along](../site/demos/survive.gif)

<kbd>⌃B</kbd> <kbd>d</kbd> detaches. So does closing the terminal. The window keeps running.

```sh
zero          # back to the window you left
zero ls       # every window and its tabs
```

## The same window in two terminals

Open a second terminal and run `zero` there. To share a window by name:

```sh
zero work     # in both terminals
```

## Split a tab

![⌃B | and ⌃B - split a tab into frames and it takes the window; ⌃B z zooms one; ⌃B x closes frames until one is left, inline again](../site/demos/split.gif)

- <kbd>⌃B</kbd> <kbd>|</kbd>: a frame to the right
- <kbd>⌃B</kbd> <kbd>-</kbd>: a frame below

Click a frame to type in it. A split tab goes fullscreen while it's split.

A frame can show any of the window's shells, too: <kbd>⌃B</kbd> <kbd>b</kbd>, pick one, <kbd>⌃V</kbd> -- tab 2's build, live, next to your editor. See [frames](frames.md).

## Another machine

```sh
zero ssh box
```

That opens your window on `box`, and copies zero there first if it isn't installed. See [ssh](ssh.md).

## Next

- [Windows and tabs](windows-and-tabs.md)
- [Settings](configuration.md): <kbd>⌃B</kbd> <kbd>o</kbd>
- [Every key and command](reference.md)
