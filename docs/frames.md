---
title: Frames and buffers
description: Split a tab into frames, and show any tab's shell or program in any frame.
section: Guide
order: 50
---

# Frames and buffers

A tab can be split into **frames**. Each frame shows a **buffer**: a shell or a program, with its screen and history. Usually a frame shows a shell of its own, but it can show any tab's buffer, from this window or another. Think of Emacs: the frame is the hole, the buffer is what you see through it.

- **windows** hold tabs
- **tabs** hold frames (one, until you split)
- **frames** show buffers, and a buffer keeps running whether a frame shows it or not

## Split

- <kbd>⌃B</kbd> <kbd>|</kbd> (or <kbd>%</kbd>): a new frame to the right, with a new shell in this folder
- <kbd>⌃B</kbd> <kbd>-</kbd> (or <kbd>"</kbd>): a new frame below

Or find "split" with <kbd>⌃B</kbd> <kbd>/</kbd>. A tab with two or more frames is shown fullscreen until it's one frame again; see [the split rule](inline-and-fullscreen.md#the-split-rule).

## Show another buffer

<kbd>⌃B</kbd> <kbd>b</kbd> lists every buffer: this window's first, the busiest on top. Type to filter by name, folder, program or window. Then:

- <kbd>↵</kbd>: show it in this frame
- <kbd>⌃V</kbd>: show it in a new frame to the right
- <kbd>⌃S</kbd>: show it in a new frame below

Before you type anything, <kbd>|</kbd> and <kbd>-</kbd> do the same as <kbd>⌃V</kbd> and <kbd>⌃S</kbd>.

Each row says where the buffer lives (`in build`, the window's name if it's elsewhere), whether something is running in it, and whether it's `put away`.

To flip through buffers without the list:

- <kbd>⌃B</kbd> <kbd>]</kbd>: this frame shows the next buffer
- <kbd>⌃B</kbd> <kbd>[</kbd>: the previous one

Some things to try:

- Keep your tests running in tab 2 and watch them from a frame next to your editor in tab 1: <kbd>⌃B</kbd> <kbd>b</kbd>, pick the tests, <kbd>⌃V</kbd>.
- Two windows, one log: show the same buffer in a frame of each. Both see it live.
- A tab with one frame can show another tab's buffer too. It stays inline, as if that buffer were its own.

A buffer is shown at most once per tab. It can be in many tabs at once.

## Put a buffer away

<kbd>⌃B</kbd> <kbd>q</kbd> takes this frame's buffer out of sight without stopping it. The frame shows the next buffer of this tab instead, or goes if there's no other. The buffer keeps running, and <kbd>⌃B</kbd> <kbd>b</kbd> lists it as `put away` until you show it again.

## Move between frames

Click a frame, or <kbd>⌃B</kbd> then an arrow key.

## Resize

- Drag a border.
- Double-click a border to even it out.
- <kbd>⌃B</kbd> <kbd>⇧←</kbd> / <kbd>⇧→</kbd> / <kbd>⇧↑</kbd> / <kbd>⇧↓</kbd>, and keep pressing the arrows.

## Zoom

<kbd>⌃B</kbd> <kbd>z</kbd> fills the tab with this frame. Press it again to go back.

## Close

<kbd>⌃B</kbd> <kbd>x</kbd> closes this frame:

- a frame showing this tab's own shell: the shell ends with it
- a frame showing another tab's buffer: it's only no longer shown here, and keeps running in its own tab

Closing the last frame closes the tab.

## Select text

Drag in a frame to select its text. Double-click a word, triple-click a line. A selection stops at the frame's border and never runs into the next frame. If the frame's program uses the mouse, hold Shift while you drag.

## Scrolling

The wheel scrolls the frame under the pointer: its program if it uses the mouse, otherwise its history.

## The bar

A tab split into frames shows `⊞3` after its name. A tab whose one frame shows another tab's buffer is named after that buffer.

## After a reboot

Frames are saved like everything else. The tab comes back split, each frame a fresh shell in its folder.
