---
title: FAQ and troubleshooting
seo_title: zero FAQ and troubleshooting: wheel, prefix, logs, reset
description: "Answers to common zero problems: the mouse wheel, terminal compatibility and versions, the prefix key, where the logs are, and how to reset zero."
section: Project
order: 130
---

# FAQ and troubleshooting

## The wheel doesn't scroll back

Check, in ◆ Settings (<kbd>⌃A</kbd> <kbd>o</kbd>):

- **Mode.** In fullscreen, and in a split tab, the terminal has no scrollback of its own. zero draws history instead.
- **Mouse & scrolling.** With `wheel` set to `zero`, zero draws history over the screen instead of using the terminal's.

A program that uses the mouse (vim, htop) gets the wheel. Over `less` or `man` the wheel sends arrow keys.

## "another version" when I run zero

The running server is a different version from the binary you ran. A server from 0.4 on hands over to the new one by itself, keeping your windows. A server from before 0.4 can't, and says so:

```sh
zero kill-server   # closes every window
zero
```

To hand over on purpose: `zero restart-server`.

## ⌃A clashes with something I use

In a shell <kbd>⌃A</kbd> goes to the start of the line: press it twice, and the second one is sent to the program.

Or pick another prefix: `a`, `b`, `g`, `t` or `]`. Set `general.prefix` in Settings, or for one run:

```sh
zero --prefix b
```

## A GUI program doesn't start, or an image doesn't paste

They need the display of the desktop you sit at (`WAYLAND_DISPLAY`, `DISPLAY` and friends). A new tab has the whole environment of the terminal you open it from. A shell that already runs is told when you come back from somewhere else, over ssh one time and at the desk the next: bash, zsh and fish take the new display, session and ssh agent before their next command. A variable you set yourself stays as you set it.

A shell started by an older zero, or one that isn't one of those three, takes them by hand:

```sh
eval "$(zero env)"       # fish: zero env | source
```

A program already running keeps what it started with: start it again.

## The clipboard

Copying and pasting work as they do outside zero, in any tab or frame, text and images. A program that asks for the clipboard itself (OSC 52, or OSC 5522 for images and files) gets an answer from the terminal you are using, and your terminal's own rules decide. If the terminal can't do that, zero reads the desktop's clipboard with `wl-paste` or `xclip`, but only just after you press a paste key: no program, near or over ssh, can read it on its own.

Middle click pastes what you selected last, in zero or anywhere else on the desktop.

## zero inside zero

Over ssh, the prefix goes to the inner zero; press it twice for the outer. zero refuses to start inside one of its own tabs on the same machine, since two bars would fight over the same keys. If you really want that, run `ZERO_NESTED=1 zero`.

## Where are the logs?

Next to the socket: `$XDG_RUNTIME_DIR/zero/default.sock.log` (`%LOCALAPPDATA%\Temp\zero\default.sock.log` on Windows).

## My terminal looks wrong

<kbd>⌃A</kbd> <kbd>r</kbd> redraws the screen.

## Reset everything

```sh
zero kill-server
rm -r ~/.config/zero ~/.local/state/zero
```

That closes every window, forgets your settings and forgets saved windows.

## Can I run two separate zeros?

Yes. Each `ZERO_SOCKET` path is its own server.

```sh
ZERO_SOCKET=/tmp/other.sock zero
```

## Does it work on Windows?

Yes, natively: no WSL or Cygwin. Each shell has a ConPTY; it can run PowerShell, cmd, Git Bash or WSL. Closing Windows Terminal doesn't stop those shells; bare `zero` opens the most recently used window. See [zero on Windows](windows.md).

## Emoji, flags and accents in names and previews

zero measures it: at start it writes a family emoji where the cursor is, asks where the cursor ended up, and puts it back (two cells further: the terminal draws a cluster as one glyph; kitty does, and answers "unknown" to DECRQM 2027, so its word isn't taken). If it does, a family emoji, a flag, a skin tone or an emoji with its selector is one glyph two cells wide, in tab names, panels and a split tab's history, and rows line up. If it doesn't, zero draws code point by code point: a flag is its two letters ("DE"), a skin tone is left out and a joined emoji shows as the emoji it joins, so a row never drifts.

`ZERO_CLUSTERS=1` or `ZERO_CLUSTERS=0` overrules the terminal's answer. Right-to-left text is left in logical order for the terminal to shape.
