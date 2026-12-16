---
title: Inline and fullscreen
seo_title: Inline vs fullscreen terminal tabs in zero
description: "zero has two modes: inline under your prompt, in your terminal's own scrollback, and fullscreen. When each one applies and how to switch between them live."
section: Guide
order: 40
---

# Inline and fullscreen

zero has two modes. Pick one in ◆ Settings (<kbd>⌃B</kbd> <kbd>o</kbd>) under Mode, or in the config file. It switches live.

![Inline: zero is one bar under your prompt, and everything above it is your terminal's own scrollback. Fullscreen: zero fills your terminal screen, frames side by side, the bar on the last row. Splitting a tab goes fullscreen; back to one frame, it's inline again.](diagrams/modes.svg)

```vibe
general {
  mode inline
}
```

## Inline (the default)

zero lives under your prompt. It starts below whatever was on screen and never clears your terminal or its scrollback. Output goes to your terminal as it is, so its scrollback, scrollbar, Shift+PgUp, search and selection are the terminal's own.

The map, find and settings open off the bar, over zero's own rows, and give them back cell for cell when they close. When one needs more room than that, the lines you had before zero go up into your terminal's scrollback first, never under the menu. Switching to fullscreen and back does the same, with the menu open or not, and the tab stays visible around the menu while it does.

Switching tabs appends the tab under a dim `── name ──` line, only what you haven't seen of it yet. Your scrollback reads in the order you saw things.

![A terminal's scrollback with zero: make's output, a dim "2 logs" line where you switched to tab 2 and the lines of it you hadn't seen, then "1 make" where you came back and what make printed meanwhile. The bar is the last line and never enters the scrollback.](diagrams/scrollback.svg)

## Fullscreen

zero fills your terminal screen, like tmux, with the bar on the last row. Leaving gives the terminal back exactly as it was. Scrolling back uses [zero's own view](scrollback.md#zeros-own-view), since the terminal keeps no scrollback in this mode.

## The split rule

Frames side by side need the full terminal screen. So in inline mode:

- a tab split into frames goes fullscreen automatically
- when it's one frame again, it comes back inline
- what was printed while it was split is then added to your terminal's scrollback, each line once

A tab with one frame stays inline ([frames](frames.md)).

In fullscreen mode every tab is fullscreen, split or not.

## Which to pick

- **Inline** if you want your terminal to feel like your terminal: native scrolling, search, selection, links and images.
- **Fullscreen** if you prefer the tmux layout: a fixed screen with the bar at the bottom, and history drawn by zero.

Images (kitty graphics, sixel, iTerm2) pass straight to your terminal in a tab with one frame. In a split tab zero draws each frame itself, so on a terminal that draws kitty graphics (kitty, WezTerm, Ghostty and others: zero asks at start) it shows a frame's images in the frame, cut to its edges, and takes them off with a panel or the history over them. Other terminals show text only in split frames.
