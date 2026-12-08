---
title: Frames
description: Split a tab into frames, and show any tab's shell in any of them.
section: Guide
order: 50
---

# Frames

Split a tab and it has **frames**, side by side. Each frame shows a shell: a new one of its own, or any other tab's, from this window or another.

That's the whole idea: windows hold tabs, a tab can be split into frames, and a frame shows a shell.

## Split

- <kbd>⌃B</kbd> <kbd>|</kbd> (or <kbd>%</kbd>): a new frame to the right, with a new shell in this folder
- <kbd>⌃B</kbd> <kbd>-</kbd> (or <kbd>"</kbd>): a new frame below

Or find "split" with <kbd>⌃B</kbd> <kbd>/</kbd>. A tab with two or more frames is shown fullscreen until it's one frame again; see [the split rule](inline-and-fullscreen.md#the-split-rule).

## Show another tab's shell

<kbd>⌃B</kbd> <kbd>b</kbd> lists every shell: this window's first, the busiest on top. Type to filter by name, folder, program or window. Then:

- <kbd>↵</kbd>: show it in this frame
- <kbd>⌃V</kbd>: show it in a new frame to the right
- <kbd>⌃S</kbd>: show it in a new frame below

Before you type anything, <kbd>|</kbd> and <kbd>-</kbd> do the same as <kbd>⌃V</kbd> and <kbd>⌃S</kbd>.

Each row says which tab the shell belongs to, whether something is running in it, and whether it's hidden.

To flip through without the list:

- <kbd>⌃B</kbd> <kbd>]</kbd>: this frame shows the next tab's shell
- <kbd>⌃B</kbd> <kbd>[</kbd>: the one before

It's the same shell, live, not a copy: type in either place and both see it. Some things to try:

- Keep your tests running in tab 2 and watch them next to your editor in tab 1: <kbd>⌃B</kbd> <kbd>b</kbd>, pick the tests, <kbd>⌃V</kbd>.
- Two windows, one log: show the same shell in a frame of each.
- Without splitting: a tab can show another tab's shell in its one frame, and it stays inline.

A shell is shown at most once per tab. It can be in many tabs at once.

## Hide a shell

<kbd>⌃B</kbd> <kbd>q</kbd> hides this frame's shell without stopping it. The frame shows another of this tab's shells instead, or goes if there's none. A hidden shell keeps running, and <kbd>⌃B</kbd> <kbd>b</kbd> lists it as `hidden` until you show it again.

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

- showing a shell of this tab: the shell ends with it
- showing another tab's shell: it's only no longer shown here, and keeps running in its own tab

Closing the last frame closes the tab.

## Select text

Drag in a frame to select its text. Double-click a word, triple-click a line. A selection stops at the frame's border and never runs into the next frame. If the frame's program uses the mouse, hold Shift while you drag.

## Scrolling

The wheel scrolls the frame under the pointer: its program if it uses the mouse, otherwise its history.

## The bar

A tab split into frames shows `⊞3` after its name. A tab whose one frame shows another tab's shell is named after that shell.

## After a reboot

Frames are saved like everything else. The tab comes back split, each frame a fresh shell in its folder.
