---
title: Scrollback
description: Scroll back with your terminal's own scrollback, or with zero's view.
section: Guide
order: 60
---

# Scrollback

Inline, scrolling back is your terminal's job. The wheel, the scrollbar, Shift+PgUp and the terminal's search all work as they do without zero.

![A terminal's scrollback with zero: make's output, a dim "2 logs" line where you switched to tab 2 and the lines of it you hadn't seen, then "1 make" where you came back and what make printed meanwhile. The scrollbar, wheel, search and selection are the terminal's own; the bar is the last line and never enters the scrollback.](diagrams/scrollback.svg)

## Why it works

zero doesn't repaint your programs into a box. Their output goes to your terminal byte for byte. The program's region is anchored at the top row, and every terminal saves lines that scroll off the top to its history. The bar stays out of it.

## The wheel

Mouse reporting is all or nothing: a program that takes clicks takes the wheel too. Every common terminal works this way. So zero does the best each terminal allows.

### kitty and WezTerm: native, with clicks

Both can be told, in band (so over ssh too), to scroll their own view. zero keeps the mouse and turns each wheel tick into that. A click, or any key, brings you back to the bottom.

Each needs a few lines in its config. **◆ Settings › Set up native scrolling** (or <kbd>s</kbd> on that page) writes them for you and keeps a `.zero-backup` of the file. Over ssh, it gives you the lines to paste on your own machine.

For kitty it's one line in `kitty.conf`:

```
remote_control_password "" scroll-window
```

For WezTerm it's a `user-var-changed` handler in `wezterm.lua`. zero asks the terminal once when it attaches; the settings page says what it found.

### Other terminals: zero lends the mouse

When you turn the wheel, zero lends your terminal the mouse, so the scrolling is your terminal's own. zero takes it back when you click in the window, press a key, or stop scrolling for a moment.

Shift+drag is always your terminal's own selection.

## zero's own view

Set `mouse.wheel` to `zero`, or use fullscreen mode. The wheel (or Shift+PgUp) scrolls back in place, drawn by zero. In a split tab, the wheel scrolls the shell in the frame under the pointer; the other frames stay visible. There is no copy mode.

- A slim scrollbar and `↑ 18 lines up · type or click to return` say where you are.
- Output keeps coming while you read. The lines you're looking at stay put and `● new output ↓` says there's more.
- Selection, links and middle-click paste work. Shift+arrows move a selection; <kbd>↵</kbd> or <kbd>y</kbd> copies.
- Typing, a click, <kbd>esc</kbd> or scrolling to the bottom takes you back.

## Search history

![⌃B h, type warning, ↵: every match lit; n jumps to an older one, N back](../site/demos/history.gif)

<kbd>⌃B</kbd> <kbd>h</kbd> searches the current tab's history, in either mode. In zero's view, <kbd>/</kbd> does the same. Every match in view is lit; <kbd>n</kbd> / <kbd>N</kbd> go to older and newer.

## How much is kept

When you attach, zero replays the tab's history into your scrollback. `zero open --history N` limits that to N rows (0 means all). Saved windows keep each tab's last 2000 lines.
