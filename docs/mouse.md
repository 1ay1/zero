---
title: Mouse
seo_title: Terminal mouse support in zero: wheel, click, drag, links
description: Who holds the mouse in zero, your terminal or zero, and what clicks, drags, the wheel, selection, links and middle-click do, in inline and fullscreen modes.
section: Guide
order: 70
---

# Mouse

## Who owns the mouse

The `mouse.owner` setting decides.

- **auto** (the default): the bar answers the mouse any time. The wheel hands the mouse to your terminal's own scrollback until you type, click back in or stop scrolling. Shift+drag is your terminal's selection.
- **terminal**: your terminal keeps the mouse while zero is idle. zero takes it only while you use it: after <kbd>⌃B</kbd>, in the menu.

Either way, zero gives the mouse to:

- a program that asks for it (vim, htop, a TUI), until it lets go
- zero itself in fullscreen, in frames, and in zero's own history view

## The bar

- Click a tab to switch, ＋ for a new tab, ✕ to close.
- Drag tabs to reorder. Middle-click closes. Double-click renames.
- Click the ⚡ window name for the [windows menu](windows-and-tabs.md#the-windows-menu).
- After <kbd>⌃B</kbd>, every key on the bar is a clickable chip.
- The wheel over the bar flips tabs.

## Select and copy

When zero holds the mouse:

- drag to select
- double-click a word, triple-click a line (all of it, even where it wrapped)
- alt+drag selects a block
- shift+click extends a selection; shift+arrows move its ends, <kbd>↵</kbd> copies

It copies through your terminal (the OSC 52 escape code), so the text reaches your clipboard even over ssh. On a Mac it also goes straight onto the clipboard with `pbcopy`, because Terminal ignores OSC 52 and iTerm2 does unless you allow it (`ZERO_COPIER` names another command). A plain click is a click, never a one-character copy. A selection stays on its text as output scrolls it up, and ends when that text changes.

Middle-click pastes what zero copied, bracketed when the program wants it.

To use your terminal's own selection instead, hold Shift while you drag.

## Links

A link (a URL in the text, or a link a program printed) underlines under the pointer, in scrollback too. Ctrl+click opens it with `xdg-open` (`open` on macOS), or whatever `ZERO_OPENER` names. Over ssh it's copied instead. Only web, file and mail links are opened.

## The pointer

The pointer changes shape: an I-beam over text, a hand over links and the bar, a grabbing hand while you drag a tab. Terminals that let programs set the pointer shape do this: kitty, foot, Ghostty, WezTerm and xterm.

## The wheel

- over the bar: flips tabs
- over a program that uses the mouse: the program's
- over `less` or `man`: arrow keys
- otherwise: scrolls back. See [scrollback](scrollback.md).

For how zero shares the mouse with your terminal inline, see [the inline mouse](inline-mouse.md).
