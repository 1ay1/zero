---
title: Windows and tabs
description: Open, find, rename and close windows and tabs, and read the tab bar.
section: Guide
order: 30
---

# Windows and tabs

Tabs organize views; shells run work.

- A **zero window** is a named workspace, not a window of your terminal app. It owns tabs and running shells.
- A **tab** contains one or more **frames**. A new tab starts with a new shell.
- A **frame** is a view that shows one of the window's shells.
- A **shell** is what runs: usually your command-line shell, but it can be another program.

For splitting frames and switching shells, see [Frames](frames.md).

## Open, return to, or name a window

```sh
zero              # the most recently used window, even from another terminal
zero work         # the window called "work", created if needed
zero open -x work # fail instead of creating it
zero new build -d # a new window, kept in the background
zero new logs -- tail -f /var/log/syslog   # run a command instead of a shell
```

Use <kbd>⌃B</kbd> <kbd>s</kbd>, the map, to choose a different window.

Inside zero's tabs, `ZERO_WINDOW` holds the window's name.

## The bar

The bar is the last line of zero. It sits right under your output and moves to the bottom row once the screen is full. (Set `bar.position` to `bottom` to keep it there.)

![The tab bar, labelled: the window chip, your tab, a spinner for output arriving, a check for a finished command, a dot for unseen output, + for a new tab, ⌃B for the menu.](diagrams/bar.svg)

- **Click** a tab to go to it, **drag** it to reorder, **double-click** to rename it, **middle-click** to close it. Hovering a tab shows ✕ in place of its number.
- The **wheel over the bar** flips through the tabs.
- **!** means a program rang the bell. A tab split into frames shows `⊞3` after its name.
- ✓ and ✗ stay until you look at the tab.
- The bar says `⌃B menu` for a few seconds after you open a window, then just `⌃B`. Hover it to see the word again.

### How tabs are named

By default, each tab pill shows the folder name (`api`). In Settings → Tabs → Tab pill, choose `program` to show the foreground program (`nvim`, `cargo`) or `title` to show the terminal title instead. Missing program/title values fall back to the next available label. A name you set with <kbd>⌃B</kbd> <kbd>,</kbd> always wins. If two folder labels have the same name, zero adds parent folders to tell them apart: `a/zero` and `b/zero`.

### On a narrow terminal

When space is tight, the bar gives up secondary details before tab names:

1. the window name and status details (like the clock or “also open” notice) shrink or disappear,
2. long tab names are shortened (`backend-service` becomes `backend…`),
3. if the names still don't fit, distant tabs scroll out of sight; `‹2` or `3›` counts the tabs hidden on each side.

A tab shown in the bar always keeps a name. Your current tab gets room first; use the wheel over the bar to move through tabs that don't fit. On very narrow terminals, the logo and status details compact further to preserve the current tab's name.

## Every key on one screen

![⌃B alone turns the bar into the keys, as chips; ⌃B ? shows every key at once](../site/demos/keys.gif)

<kbd>⌃B</kbd> <kbd>?</kbd> shows every key, grouped into tabs, frames and windows, and what the mouse does. Click any key on it to do that.

## The windows menu

![⌃B s: the window's tabs, a split tab's frames under it, a hidden shell at the end, each previewed live as you move](../site/demos/panel.gif)

<kbd>⌃B</kbd> <kbd>s</kbd>, or click the ⚡ window name. It's the map of everything: whatever you select plays live beside the list. (To put a shell in the frame you're in, <kbd>⌃B</kbd> <kbd>b</kbd> is quicker: see [frames](frames.md#show-another-shell).)

```
▣ app  3 tabs · 1 hidden · this window
  │ 1 tests       ~/src/app        now
  │   ├ ◫ 1 vim                            a split tab's frames, under it
  │   └ ◫ 2 tests  · has the keys
  │ 2 serve       ~/src/app        now
  ╰ 3 vim         ~/src/app        now
  ○ sleep         hidden  → ↵ shows it here    a hidden shell
```

<kbd>↵</kbd> does what the row is: goes to the tab, to the frame (it gets the keys), or shows the hidden shell in your frame. The footer says which.

On any row of this window with a shell (a tab, a frame, a hidden shell), <kbd>⌃V</kbd> shows that shell in a new frame beside yours, <kbd>⌃S</kbd> below. A frame row's ✕ (or <kbd>x</kbd>) closes that frame; a hidden shell's ✕ ends it. If something running would end, it asks first: **End it**, **Keep running** (the frame goes, the shell runs on, hidden), or **Cancel**.

Each tab row says what the tab last ran and how it went, and its folder:

- `◌ cargo build 42s`: still running, for 42 seconds
- `✓ make`: finished
- `✗ make deploy`: failed
- `▣ nvim`: a full-screen program

In the menu:

- Select a **window** and all its tabs show as live cards. Click one to go there.
- Its header counts its tabs and its hidden shells (`3 tabs · 1 hidden`).
- In the inline menu, <kbd>⌃Z</kbd> on a tab zooms it to fill the terminal; the live fullscreen menu already shows the selected tab at full size. <kbd>←</kbd> <kbd>→</kbd> flip, <kbd>↵</kbd> goes there, <kbd>⌃Z</kbd> or <kbd>esc</kbd> comes back.
- Rename, close, new window and detach are in the menu too.
- Machines you've `zero ssh`'d to are listed with their windows. See [ssh](ssh.md#remote-windows-in-the-menu).

## Find anything

![⌃B /: type and it finds windows, tabs, actions and settings](../site/demos/find.gif)

<kbd>⌃B</kbd> <kbd>/</kbd>, or <kbd>/</kbd> in the menu. Type to match windows, tabs (by name, program, folder or title), actions like "new tab" and every setting choice like "accent pink". <kbd>↵</kbd> does it. If nothing matches, <kbd>↵</kbd> opens a new window by that name.

## Rename

- A tab: <kbd>⌃B</kbd> <kbd>,</kbd>, or double-click it.
- A window: from the menu, or `zero rename old new`.

## Close

- A tab: <kbd>⌃B</kbd> <kbd>x</kbd>, its ✕ on the bar, or a middle click on it. zero asks only when a running shell would end (the `tabs.confirm_close` setting: `busy` by default). The bar asks right where you are: <kbd>↵</kbd> closes, <kbd>k</kbd> **Keep running** closes the tab but keeps its shell running, hidden (<kbd>⌃B</kbd> <kbd>b</kbd> shows it again), <kbd>esc</kbd> keeps the tab; anything else keeps it and goes to the tab as typed. Closed from the menu, the menu asks the same. A shell another tab also shows never ends with this one: the bar says where it lives on. See [frames](frames.md#close).
- A window and all its tabs: `zero close work`, or from the menu.

## One window, several terminals

Run `zero work` in two terminals and both show the window called `work`. Each can be on its own tab.

![A big terminal and a small one both show the window work. The terminal you typed in last sizes the tab, so its program fits exactly; the other shows the same tab, following the cursor, with a "fit here" chip that gives the tab its size instead.](diagrams/two-terminals.svg)

Scrolling in a terminal makes it the active terminal for sizing too, even when the wheel scrolls that terminal's own inline history.
