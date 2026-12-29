---
title: Scrollback
seo_title: Native scrollback in a terminal multiplexer: no copy mode
description: Keep your terminal's own scrollback, search and selection with a multiplexer: no tmux copy mode. How zero keeps scrollback native, or opens its own view.
section: Guide
order: 60
---

# Scrollback

Inline, scrolling back is your terminal's job. The wheel, the scrollbar, Shift+PgUp and the terminal's search all work as they do without zero.

![A terminal's scrollback with zero: make's output, a dim "2 logs" line where you switched to tab 2 and the lines of it you hadn't seen, then "1 make" where you came back and what make printed meanwhile. The scrollbar, wheel, search and selection are the terminal's own; the bar is the last line and never enters the scrollback.](diagrams/scrollback.svg)

## Why it works

zero doesn't repaint your programs into a box. Their output goes to your terminal byte for byte. The program's region is anchored at the top row, and every terminal saves lines that scroll off the top to its history. The bar stays out of it.

## The wheel

Mouse reporting is all or nothing: a program that takes clicks takes the wheel too, on every common terminal. So when you turn the wheel, zero lends your terminal the mouse, and the scrolling is your terminal's own: its scrollbar, its speed, its search. zero takes the mouse back when you press a key, click back into the window, or stop scrolling: about a third of a second after the last tick (under a second after a long scroll), with nothing shown on the bar meanwhile.

This works the same on every terminal, with nothing to set up and nothing of the terminal's changed.

After you scroll, your terminal may still show older lines when zero has the mouse again. It reports a click by where it lands on what *it* shows, and no terminal says how far back that is, so zero can't tell which line you mean. Until a key brings the view back to the bottom (every terminal does that), zero doesn't select or underline links over the text. A press there hands the mouse to your terminal, and your next drag is the terminal's own selection, on the line you see. The bar keeps working throughout.

Shift+drag is always your terminal's own selection.

## Resizing, and `clear`

In fullscreen, resizing the window while you read back keeps you on the text you were reading, at any width.

Resize the window as often as you like, even while output streams: every line stays in your scrollback exactly once, in order. Narrower, your terminal rewraps lines (and zero's bar, as wide as the window); zero follows what it did, row for row, and asks your terminal where its cursor went to be sure. Wider or taller, the extra room goes under your prompt: lines your terminal pulled down from its scrollback go back up, so nothing is painted over.

A program's `clear` clears its screen. It doesn't empty your terminal's scrollback: with zero, that scrollback holds every tab's history, not only this one's.

## zero's own view

Set `mouse.wheel` to `zero`, or use fullscreen mode. The wheel (or Shift+PgUp) scrolls back in place, drawn by zero. In a split tab, the wheel scrolls the shell in the frame under the pointer; the other frames stay where they are, scrolled back or live. There is no copy mode.

In fullscreen, each tab keeps its own place: go to another tab and back, and you're on the text you left, whatever was printed meanwhile. (Typing in a tab takes it back to live, as ever.)

Two terminals on the same tab each scroll it on their own. To have them scroll together, as tmux does, set `mouse.live_view` to `on`: scroll in one and every fullscreen terminal showing that tab goes there; type, or press <kbd>esc</kbd>, and they are all live again.

- A slim scrollbar and `↑ 18 of 240 lines up · type or click to return` (how far up, of all the history there is) say where you are.
- Output keeps coming while you read, however much. The lines you're looking at stay put (with a selection on them) and `● new output ↓` says there's more. Only typing, a click, <kbd>esc</kbd> or scrolling to the bottom takes you back, and the screen is then the program's as it is.
- Selection, links and middle-click paste work. Shift+arrows move a selection; <kbd>↵</kbd> or <kbd>y</kbd> copies. A selection stays while its rows are on screen, even if the program rewrites them (a spinner, a streamed answer): it ends when they scroll away, or the screen is cleared.
- Typing, a click, <kbd>esc</kbd> or scrolling to the bottom takes you back.

## Search history

![⌃A h, type warning, ↵: every match lit; n jumps to an older one, N back](../site/demos/history.gif)

<kbd>⌃A</kbd> <kbd>h</kbd> searches the current tab's history, in either mode. In zero's view, <kbd>/</kbd> does the same. Every match in view is lit; <kbd>n</kbd> / <kbd>N</kbd> go to older and newer.

## How much is kept

When a terminal first shows a tab, zero replays the tab's history into your scrollback: its newest 2 MB or so, which is all of it for an ordinary log. A tab full of a full-screen program's redraws can hold tens of megabytes of colours and cursor moves, and your terminal would have to read every byte before showing the tab, so a dim line marks where the replay starts: `⋯ 8,120 earlier lines of this tab are in zero's history · ⌃A h`. They're still there: <kbd>⌃A</kbd> <kbd>h</kbd> searches them, and zero's own view scrolls them. `zero open --history N` replays at most N rows (still within those 2 MB). Saved windows keep each tab's last 2000 lines.
