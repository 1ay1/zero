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

Press <kbd>⌃B</kbd> on its own. The bar turns into the keys you can press next, as chips you can click. Press a key or click a chip. Press <kbd>⌃B</kbd> twice to send it to the program.

You never need to learn the keys: everything is on the bar and in the menu.

## Tabs

- <kbd>⌃B</kbd> <kbd>c</kbd>, or click **＋** on the bar: a new tab
- <kbd>⌃B</kbd> <kbd>n</kbd> / <kbd>p</kbd>, or click a tab: switch
- <kbd>⌃B</kbd> <kbd>1</kbd>–<kbd>9</kbd>: go to that tab
- <kbd>⌃B</kbd> <kbd>x</kbd>, or hover a tab and click ✕: close it

## Leave and come back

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

- <kbd>⌃B</kbd> <kbd>|</kbd>: a frame to the right
- <kbd>⌃B</kbd> <kbd>-</kbd>: a frame below

Click a frame to type in it. A split tab goes fullscreen while it's split.

A frame can show any tab's shell, too: <kbd>⌃B</kbd> <kbd>b</kbd>, pick one, <kbd>↵</kbd>. Watch tab 2's build next to your editor without switching tabs. See [frames and buffers](frames.md).

## Another machine

```sh
zero ssh box
```

That opens your window on `box`, and copies zero there first if it isn't installed. See [ssh](ssh.md).

## Next

- [Windows and tabs](windows-and-tabs.md)
- [Settings](configuration.md): <kbd>⌃B</kbd> <kbd>o</kbd>
- [Every key and command](reference.md)
