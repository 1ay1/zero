---
title: Frames
seo_title: Terminal split panes in zero: frames, zoom and focus
description: Split a zero tab into frames that each run a shell of their own in the same folder. Focus, zoom and close frames by key or mouse, then return to inline.
section: Guide
order: 50
---

# Frames

A tab holds one or more **frames**, and every frame runs a shell of its own. With one frame a tab sits inline in your terminal; with two or more it fills the terminal screen, until it's back to one.

That's the whole model: windows, tabs, frames.

## Split

![⌃B | and ⌃B - split a tab into frames and fill the terminal screen; ⌃B z zooms one; ⌃B x closes frames until one is left, inline again](../site/demos/split.gif)

- <kbd>⌃B</kbd> <kbd>|</kbd> (or <kbd>%</kbd>): a new frame to the right
- <kbd>⌃B</kbd> <kbd>-</kbd> (or <kbd>"</kbd>): a new frame below

The new frame starts a new shell in the folder of the frame you were in.

## Close

<kbd>⌃B</kbd> <kbd>x</kbd> closes the frame you're in, and its shell ends. Closing a tab's last frame closes the tab, and closing a tab ends all of its shells.

zero asks first when something is running (the `tabs.confirm_close` setting: `busy` by default, or `always`, or `never`). The question is on the bar:

```
✕  Close tab build?  make is running            ↵ Close tab   esc Keep it open
```

Each choice carries its key: <kbd>↵</kbd> (or <kbd>y</kbd>) closes, <kbd>esc</kbd> (or <kbd>n</kbd>) keeps it. A click on either does the same.

## Every frame says what it shows

![Three frames, each titled on the line above it: 1 vim, 2 tests, 3 serve. ⌃B w shows a big number in each; 1 moves the keys to the editor. ⌃B z zooms one, and the bar says ▣ 1/3.](../site/demos/frames.gif)

The line above each frame is its title: its one-key label (`1`–`9`, then `a`–`z` through frame 35), `●` if something runs in it, its name, and what it runs. The frame with the keys is lit.

## Move, resize, zoom

- **Move:** click a frame or its title, or <kbd>⌃B</kbd> then an arrow key. Or <kbd>⌃B</kbd> <kbd>w</kbd>: every frame shows a big label; press it.
- **Resize:** drag a border (double-click it to even it out), or <kbd>⌃B</kbd> <kbd>⇧←</kbd> / <kbd>⇧→</kbd> / <kbd>⇧↑</kbd> / <kbd>⇧↓</kbd>, and keep pressing the arrows.
- **Zoom:** <kbd>⌃B</kbd> <kbd>z</kbd>, or a double-click on its title, fills the tab with this frame; again to go back. The bar shows `▣ 1/3` while one of three is zoomed.

## Select and scroll

Drag in a frame to select its text: double-click selects a word, triple-click a line. A selection stops at the frame's border. If the program uses the mouse, hold Shift while you drag. The wheel over a frame scrolls that frame's history.

## The bar and the map

A tab with several frames shows `⊞3` after its name (`▣ 1/3` while zoomed). Unless you rename it, a tab is named after its focused frame. In the map (<kbd>⌃B</kbd> <kbd>s</kbd>) its frames are listed under it, each previewed live; ↵ on one goes there, ✕ closes it.

## Inline again

When a split tab is back to one frame, it's inline again, and what that frame printed meanwhile goes into your terminal's scrollback, each line once. See [the split rule](inline-and-fullscreen.md#the-split-rule).

## After a reboot

After a crash or reboot, each frame's shell starts fresh in its saved folder. The tabs and frame layouts return, with the old output underneath.
