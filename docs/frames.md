---
title: Frames
description: A window's shells, and the frames that show them.
section: Guide
order: 50
---

# Frames

## The model

A window owns shells, which run, and tabs, which organize what you see.

![A window called work has three shells: tests, vim and server. Tab 1 has one frame showing tests. Tab 2 has two frames, showing tests and vim. So tests is in two frames at once, live in both; server is in no frame, hidden and still running.](diagrams/model.svg)

- Every new tab starts a shell. A tab contains one or more **frames**. With one frame it sits inline in your terminal; with two or more it fills the terminal screen.
- A **frame** is a view of one shell. Splitting adds a frame, not a shell: at first, both frames show the same live shell. One shell can appear in several frames at once, and typing in any of them reaches that same shell. A frame can also show any other shell in the window.
- A **shell** keeps running even when no frame is showing it.

That's the model. The rest of this page is keys.

## Split

![⌃B | and ⌃B - split a tab into frames and fill the terminal screen; ⌃B z zooms one; ⌃B x closes frames until one is left, inline again](../site/demos/split.gif)

- <kbd>⌃B</kbd> <kbd>|</kbd> (or <kbd>%</kbd>): a new frame to the right, showing the shell you're in
- <kbd>⌃B</kbd> <kbd>-</kbd> (or <kbd>"</kbd>): a new frame below, also showing that shell

Both frames are live views of the same shell. In the new frame, <kbd>⌃B</kbd> <kbd>q</kbd> starts a fresh shell in the same folder; <kbd>⌃B</kbd> <kbd>b</kbd> switches it to any existing shell in the window.

## Show another shell

Two keys, two jobs:

- <kbd>⌃B</kbd> <kbd>s</kbd> is the **map**: every window, its tabs, a split tab's frames, its hidden shells. Use it to look around and go somewhere.
- <kbd>⌃B</kbd> <kbd>b</kbd> is the **picker**: just this window's shells, to put one in the frame you're in.

![Three tabs: tests, a server and a shell. In tab 3, ⌃B b opens on this shell; typing "tes" filters to tests, ↵ shows it here, and ⌃B ] steps through the shells; ⌃V shows one beside it.](../site/demos/shells.gif)

<kbd>⌃B</kbd> <kbd>b</kbd> is the quick way to put a shell in this frame. It lists this window's shells, one row each, and opens with the shell already here selected. Each row shows status, home tab, running process, folder, and creation age (`new 2h`); a distinct terminal title appears when there is one. Inline and fullscreen, the selected shell's live screen sits above the list. The preview is a temporary overlay: it doesn't scroll or add lines to your terminal's scrollback. There is no shell-preview zoom action. Type to filter by name, folder or program. Then:

![A tab shows vim. ⌃B b lists the window's shells: tests, in tab 1, and server, hidden. With tests picked: ↵ shows it in this frame instead of vim, ⌃V in a new frame to the right, ⌃S in a new frame below.](diagrams/show-shell.svg)

- <kbd>↵</kbd>: show it in this frame
- <kbd>⌃V</kbd>: show it in a new frame to the right
- <kbd>⌃S</kbd>: show it in a new frame below

The filtered rows say where the shell is shown (`tab 2`, `here`, `2 views` when it's in several frames) or that it's `hidden` (○), and what's running in it (●).

To flip through them in this frame without the list: <kbd>⌃B</kbd> <kbd>]</kbd> for the next shell, <kbd>⌃B</kbd> <kbd>[</kbd> for the one before.

For example:

- **Watch your tests from your editor's tab.** The tests run in tab 2. In tab 1, press <kbd>⌃B</kbd> <kbd>b</kbd>, pick the tests and press <kbd>⌃V</kbd>. They're live beside your editor, and still in tab 2.
- **Glance at a shell without splitting.** <kbd>⌃B</kbd> <kbd>b</kbd> and then <kbd>↵</kbd> swaps what this frame shows. You stay inline, and <kbd>⌃B</kbd> <kbd>[</kbd> takes you back.

A shell can be in several frames at once, even in one tab: the frame you type in sizes it, the others show it cropped. Frames show only their own window's shells; another window's shells stay there.

## Open a new shell in this frame

<kbd>⌃B</kbd> <kbd>q</kbd> replaces this frame's shell with a fresh shell in the same folder. The original keeps running; if no other frame shows it, it becomes hidden. While a window has hidden shells, the bar says so on the right, `○ 2 hidden`; click it for the list. <kbd>⌃B</kbd> <kbd>b</kbd> lists them first, marked `hidden`, so you can show them again.

## Close

![⌃B x on a tab or frame: if its shell is shown in another tab too, no question, it runs on there. If it is running something, the bar asks Close, Keep running or Cancel: ↵ ends the shell, k closes the tab but keeps the shell running, hidden (○ 1 hidden, ⌃B b shows it again), esc closes nothing.](diagrams/close.svg)

<kbd>⌃B</kbd> <kbd>x</kbd> closes this frame, and its shell ends with it. There's one exception: if another frame still shows the shell, it keeps running there, and the bar says where (`frame closed · its shell still shown in tab 2`). Closing a tab's last frame closes the tab.

Closing a tab works the same way. Its shells end unless a frame in another tab shows them, or you hid them with <kbd>⌃B</kbd> <kbd>q</kbd>.

![A busy tab is closed with ⌃B x: the bar asks Close, Keep running or Cancel; k keeps it running, hidden, and the bar counts ○ 1 hidden; ⌃B b lists it first with its screen live underneath; ↵ brings it back, still counting](../site/demos/close.gif)

zero only asks when something running would end (the `tabs.confirm_close` setting: `busy` by default, or `always`, or `never`). The question is on the bar, and the choice that keeps things is always in it:

```
✕ Close 2 build?  make is running      [ Close ]  [ Keep running ]  [ Cancel ]   ↵ k esc
✕ Close this frame?  make is running   [ End it ]  [ Keep running ]  [ Cancel ]   ↵ k esc
```

- <kbd>↵</kbd> (or <kbd>y</kbd>): close, and the running shell ends.
- <kbd>k</kbd> **Keep running**: the tab or frame goes, the shell keeps running, hidden. <kbd>⌃B</kbd> <kbd>b</kbd> shows it again.
- <kbd>esc</kbd> (or <kbd>n</kbd>): nothing closes.

Keep running is offered when the window has another tab to keep the shell in. After closing, the bar says what happened to the shells.

So nothing ever ends while you can still see it, and nothing keeps running out of sight unless you chose to keep it.

## Every frame says what it shows

![Three frames, each titled on the line above it: 1 vim, 2 tests, 3 serve. ⌃B w shows a big number in each; 1 moves the keys to the editor. ⌃B z zooms one, and the bar says ▣ 1/3.](../site/demos/frames.gif)

The line above each frame is its title: its one-key label (`1`–`9`, then `a`–`z` through frame 35), `●` if something runs in it, the shell's name, and what it runs. The frame with the keys is lit. The title also says when it matters:

- `same shell as frame 2`: the same shell is in another frame of this tab
- `from tab 2 build`: it's another tab's shell, shown here too
- `cropped, frame 1 sizes it`: another frame sizes the shell, so this one shows it cut to fit, or with a dotted margin where it ends

## Move, resize, zoom

- **Move:** click a frame or its title, or <kbd>⌃B</kbd> then an arrow key. Or <kbd>⌃B</kbd> <kbd>w</kbd>: every frame shows a big label (`1`–`9`, then `a`–`z` through frame 35); for more, use arrows or the map.
- **Resize:** drag a border (double-click it to even it out), or <kbd>⌃B</kbd> <kbd>⇧←</kbd> / <kbd>⇧→</kbd> / <kbd>⇧↑</kbd> / <kbd>⇧↓</kbd>, and keep pressing the arrows.
- **Zoom:** <kbd>⌃B</kbd> <kbd>z</kbd>, or a double-click on its title, fills the tab with this frame; again to go back. The bar shows `▣ 1/3` while one of three is zoomed.

## Select and scroll

Drag in a frame to select its text: double-click selects a word, triple-click a line. A selection stops at the frame's border. If the program uses the mouse, hold Shift while you drag. In fullscreen, scrolling over a frame makes it the size owner of its shell before scrolling its history; this still works while history is open, so successive wheel turns can move sizing between frames. If another frame still shows that shell, it keeps its own size and marks the extra area with a dim dotted `empty` pattern.

## The bar

A tab with several frames shows `⊞3` after its name (`▣ 1/3` while zoomed). Unless you rename it, a tab is named after the shell in its focused frame. In the menu (<kbd>⌃B</kbd> <kbd>s</kbd>) its frames are listed under it, each previewed live.

## Inline or fullscreen

A tab with one frame is inline, whatever shell it shows. A tab with two or more frames fills your terminal screen until it's back to one frame. What the shell printed in the meantime is then added to your terminal's scrollback, each line once. See [the split rule](inline-and-fullscreen.md#the-split-rule).

## After a reboot

After a crash or reboot, each saved shell starts fresh in its saved folder. The tabs and frame layout return, with the old output underneath.
