---
title: Windows and tabs
description: Open, find, rename and close windows and tabs, and read the tab bar.
section: Guide
order: 30
---

# Windows and tabs

zero has two things to learn.

- A **window** is what you open in a terminal. Run `zero` in another terminal and you get another window, like a browser's "new window".
- A window holds **tabs**, each its own shell.
- A tab can be split into **panes**. See [panes](panes.md).

There are no sessions to manage.

## Open a window by name

```sh
zero              # the window you left, or a new one
zero work         # the window called "work", created if needed
zero open -x work # fail instead of creating it
zero new build -d # a new window, kept in the background
zero new logs -- tail -f /var/log/syslog   # run a command instead of a shell
```

Inside zero's tabs, `ZERO_WINDOW` holds the window's name.

## The bar

The bar sits right under your output and pins to the bottom once the screen is full (or set `bar.position` to `bottom`).

- Tabs are named after what runs in them (`nvim`, `cargo`) or where they are (`api`).
- A spinner `⠦` turns while output arrives in a tab you're not looking at.
- ✓ means a command finished while you were elsewhere; ✗ means it failed. They stay until you look.
- `!` is a bell, `•` is new output.
- A split tab shows as `zero ⊞3`.
- Click a tab to switch. Hover for ✕. Click ＋ for a new tab.
- Drag tabs to reorder. Middle-click closes. Double-click renames.
- The wheel over the bar flips tabs.

## The windows menu

<kbd>⌃B</kbd> <kbd>s</kbd>, or click the ⚡ window name.

It lists every window and tab. The tab you're on fills the window behind the list, live and at real size. Each row says what the tab last ran and how it went (`◌ cargo build 42s`, `✓ make`, `✗ make deploy`, `▣ nvim`) and its folder.

- Select a **window** and all its tabs show as live cards. Click one to go there.
- <kbd>␣</kbd> on a tab zooms it across the whole window. <kbd>←</kbd> <kbd>→</kbd> flip, <kbd>↵</kbd> goes there, <kbd>esc</kbd> comes back.
- Rename, close, new window and detach are in the menu too.
- Machines you've `zero ssh`'d to are listed with their windows. See [ssh](ssh.md#remote-windows-in-the-menu).

## Find anything

<kbd>⌃B</kbd> <kbd>/</kbd>, or <kbd>/</kbd> in the menu. Type to match windows, tabs (by name, program, folder or title), actions like "new tab" and every setting choice like "accent pink". <kbd>↵</kbd> does it. If nothing matches, <kbd>↵</kbd> opens a new window by that name.

## Rename

- A tab: <kbd>⌃B</kbd> <kbd>,</kbd>, or double-click it.
- A window: from the menu, or `zero rename old new`.

## Close

- A tab: <kbd>⌃B</kbd> <kbd>x</kbd>. Whether it asks first is the `tabs.confirm_close` setting (`busy` by default).
- A window and all its tabs: `zero close work`, or from the menu.

## One window, several terminals

Run `zero work` in two terminals and both show the window called `work`. Each can be on its own tab.
