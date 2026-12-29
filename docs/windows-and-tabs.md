---
title: Windows and tabs
seo_title: Windows and tabs: persistent terminal tabs in zero
description: Open, find, rename and close zero windows and tabs, switch between them by key or mouse, and read the tab bar. A window is a named workspace that survives.
section: Guide
order: 30
---

# Windows and tabs

- A **zero window** is a named workspace, not a window of your terminal app. It holds tabs.
- A **tab** holds one or more **frames**. A new tab starts with one frame.
- Every **frame** runs its own **shell**: usually your command-line shell, but it can be another program.

For splitting frames, see [Frames](frames.md).

## Open, return to, or name a window

```sh
zero              # the most recently used window, even from another terminal
zero work         # the window called "work", created if needed
zero open -x work # fail instead of creating it
zero new build -d # a new window, kept in the background
zero new logs -- tail -f /var/log/syslog   # run a command instead of a shell
```

Use <kbd>⌃A</kbd> <kbd>s</kbd>, the map, to choose a different window.

Inside zero's tabs, `ZERO_WINDOW` holds the window's name.

## The bar

The bar is the last line of zero. It sits right under your output and moves to the bottom row once the screen is full. (Set `bar.position` to `bottom` to keep it there.)

![The tab bar, labelled: the window chip, your tab, a spinner for output arriving, a check for a finished command, a dot for unseen output, + for a new tab, ⌃A for the menu.](diagrams/bar.svg)

- **Click** a tab to go to it, **drag** it to reorder (or <kbd>⌃A</kbd> <kbd><</kbd> / <kbd>></kbd>), **double-click** to rename it, **middle-click** to close it. Hovering a tab shows ✕ in place of its number.
- The **wheel over the bar** flips through the tabs.
- **!** means a program rang the bell. A tab split into frames shows `⊞3` after its name.
- ✓ and ✗ stay until you look at the tab: a command that finished, or failed, while you were on another one. They work with no setup in bash, zsh and fish. zero starts bash and zsh with small hooks that report each command's start and exit status (OSC 133), the way Ghostty and kitty do; your own startup files still run, untouched. (macOS's own bash, 3.2, is too old for it and is started as it always was; a Homebrew bash gets the hooks.) `ZERO_NO_SHELL_INTEGRATION=1` turns that off.
- The bar says `⌃A menu` for a few seconds after you open a window, then just `⌃A`. Hover it to see the word again.

### How tabs are named

By default, each tab pill shows the folder name (`api`). In Settings → Tabs → Tab names, choose `program` to show the foreground program (`nvim`, `cargo`) or `title` to show the terminal title instead; the map and find use the same names. Missing program/title values fall back to the next available label. A name you set with <kbd>⌃A</kbd> <kbd>,</kbd> always wins. If two folder labels have the same name, zero adds parent folders to tell them apart: `a/zero` and `b/zero`. Tabs in the very same folder get what runs in them on the bar: `web · nvim`, `web · npm`, and plain `web` for one at its prompt.

### On a narrow terminal

When space is tight, the bar gives up secondary details before tab names:

1. the window name and status details (like the “also open” notice) shrink or disappear,
2. long tab names are shortened (`backend-service` becomes `backend…`),
3. if the names still don't fit, distant tabs scroll out of sight; `‹2` or `3›` counts the tabs hidden on each side.

A tab shown in the bar always keeps a name. Your current tab gets room first; use the wheel over the bar to move through tabs that don't fit. On very narrow terminals, the logo and status details compact further to preserve the current tab's name.

## Every key on one screen

![⌃A alone turns the bar into the keys, as chips; ⌃A ? shows every key at once](../site/demos/keys.gif)

<kbd>⌃A</kbd> <kbd>?</kbd> shows every key, grouped into tabs, frames and windows, and what the mouse does. Click any key on it to do that.

## The windows menu

![⌃A s: the window's tabs, a split tab's frames under it, each previewed live as you move](../site/demos/panel.gif)

<kbd>⌃A</kbd> <kbd>s</kbd>, or click the ⚡ window name. It's the map of everything: whatever you select plays live beside the list.

```
▣ app  3 tabs · this window
  │ 1 tests       ~/src/app        now
  │   ├ ◫ 1 vim                            a split tab's frames, under it
  │   └ ◫ 2 tests  · has the keys
  │ 2 serve       ~/src/app        now
  ╰ 3 vim         ~/src/app        now
```

<kbd>↵</kbd> goes to the tab, or to the frame (it gets the keys).

A frame row's ✕ (or <kbd>x</kbd>) closes that frame and its shell. If something is running there, it asks first: **Close** or **Cancel**.

Each tab row says what the tab last ran and how it went, and its folder:

- `◌ cargo build 42s`: still running, for 42 seconds
- `✓ make`: finished
- `✗ make deploy`: failed
- `▣ nvim`: a full-screen program

In the menu:

- Select a **window** and all its tabs show as live cards. Click one to go there.
- Its header counts its tabs (`3 tabs`).
- Inline, fullscreen or split, the menu is the same panel: the selected row's live screen above the list. <kbd>↵</kbd> goes there, <kbd>esc</kbd> comes back.
- Rename, close, new window and detach are in the menu too.

## Find anything

![⌃A /: type and it finds windows, tabs, actions and settings](../site/demos/find.gif)

<kbd>⌃A</kbd> <kbd>/</kbd>, or <kbd>/</kbd> in the menu. Type to match windows, tabs (by name, program, folder or title), actions like "new tab" and every setting choice like "accent pink". <kbd>↵</kbd> does it. If nothing matches, <kbd>↵</kbd> opens a new window by that name.

## Rename

- A tab: <kbd>⌃A</kbd> <kbd>,</kbd>, or double-click it.
- A window: from the menu, or `zero rename old new`.

## Close

- A tab: <kbd>⌃A</kbd> <kbd>x</kbd> in its last frame, its ✕ on the bar, or a middle click on it. Closing a tab ends its shells. zero asks only when something is running (the `tabs.confirm_close` setting: `busy` by default). The bar asks right where you are, each choice with its key on it: `✕ Close tab build?  make is running   ↵ Close tab   esc Keep it open`. <kbd>↵</kbd> or <kbd>y</kbd> closes, <kbd>esc</kbd> or <kbd>n</kbd> keeps the tab. Closed from the menu, the menu asks the same. See [frames](frames.md#close).
- A window and all its tabs: `zero close work`, or from the menu.

## One window, several terminals

Run `zero work` in two terminals and both show the window called `work`. Switch tabs in one and the other comes along, unless it is being typed in: then it stays on its tab, and what you type goes where you typed it. From there each is on its own tab, with its own size, until they're on the same one again.

![A big terminal and a small one both show the window work. The terminal you typed in last sizes the tab, so its program fits exactly; the other shows the same tab, following the cursor, with a "fit here" chip that gives the tab its size instead.](diagrams/two-terminals.svg)

Scrolling in a terminal makes it the active terminal for sizing too, even when the wheel scrolls that terminal's own inline history. Once zero's history is open there, it only reads: output, and typing in another terminal, neither move the text you're on nor lose the other terminal its size. And when the other terminal takes the size, what you're reading stays exactly as it is, at your width, until you scroll here again (with [Live view](scrollback.md) on, the two scroll together instead).

A terminal smaller than the tab shows the part with the cursor in it, across as well as down: a line typed past its edge takes it along. It stays where it is while a program only draws elsewhere for a moment.

Two people typing in one tab at once, in terminals of two sizes: every key goes in as it's typed, and the tab doesn't change size at each. It keeps the size it has until the terminal it fits pauses for a moment.

Going back and forth loses nothing: what was printed while a terminal only looked on goes into its scrollback when you use it again, once. And a terminal that only looks on never holds up the one you work in: on a slow link (a phone over ssh) it skips to the newest screen instead of working through every one before it.

The tab remembers the size of the terminal you used it in last. When that terminal detaches, closes, or moves to another window, the tab keeps that size: a terminal still showing it goes on mirroring, its bar saying `↕ 100×29 · size kept`, until you type in it, click into it, scroll it, or click the chip.
