---
title: Inline and fullscreen
description: The two ways zero shows a window, and when each one is used.
section: Guide
order: 40
---

# Inline and fullscreen

zero has two modes. Pick one in ◆ Settings (<kbd>⌃B</kbd> <kbd>o</kbd>) under Mode, or in the config file. It switches live.

```vibe
general {
  mode inline
}
```

## Inline (the default)

zero lives under your prompt. It starts below whatever was on screen and never clears your terminal or its scrollback. Output goes to your terminal as it is, so its scrollback, scrollbar, Shift+PgUp, search and selection are the terminal's own.

Switching tabs appends the tab under a dim `── name ──` line, only what you haven't seen of it yet. Your scrollback reads in the order you saw things.

## Fullscreen

zero takes the whole window, like tmux, with the bar on the last row. Leaving gives the terminal back exactly as it was. Scrolling back uses [zero's own view](scrollback.md#zeros-own-view), since the terminal keeps no scrollback in this mode.

## The split rule

Frames side by side need the whole window. So in inline mode:

- a tab split into frames goes fullscreen automatically
- when it's one frame again, it comes back inline
- what was printed while it was split is then added to your terminal's scrollback, each line once

A tab with one frame stays inline whatever that frame shows: its own shell, or another tab's ([frames and buffers](frames.md)). Showing another buffer adds it under a dim `── name ──` line, like switching tabs.

In fullscreen mode every tab is fullscreen, split or not.

## Which to pick

- **Inline** if you want your terminal to feel like your terminal: native scrolling, search, selection, links and images.
- **Fullscreen** if you prefer the tmux layout: a fixed screen with the bar at the bottom, and history drawn by zero.
