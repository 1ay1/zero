---
title: FAQ and troubleshooting
description: Answers to common problems: the wheel, versions, the prefix, logs and resetting.
section: Project
order: 130
---

# FAQ and troubleshooting

## The wheel doesn't scroll back

Check, in ◆ Settings (<kbd>⌃B</kbd> <kbd>o</kbd>):

- **Mode.** In fullscreen, and in a split tab, the terminal has no scrollback of its own. zero draws history instead.
- **Mouse & scrolling.** The page says how the wheel works in this terminal. With `wheel` set to `zero`, zero draws history over the screen instead of using the terminal's.
- **kitty or WezTerm.** Native scrolling needs a few lines in their config. **Set up native scrolling** on that page writes them. See [scrollback](scrollback.md#kitty-and-wezterm-native-with-clicks).

A program that uses the mouse (vim, htop) gets the wheel. Over `less` or `man` the wheel sends arrow keys.

## "another version" when I run zero

The running server is a different version from the binary you ran. A server from 0.4 on hands over to the new one by itself, keeping your windows. A server from before 0.4 can't, and says so:

```sh
zero kill-server   # closes every window
zero
```

To hand over on purpose: `zero restart-server`.

## ⌃B clashes with something I use

Pick another prefix: `b`, `a`, `g`, `t` or `]`. Set `general.prefix` in Settings, or for one run:

```sh
zero --prefix a
```

Or press <kbd>⌃B</kbd> twice to send it to the program.

## zero inside zero

Over ssh, the prefix goes to the inner zero; press it twice for the outer. zero refuses to start inside one of its own tabs on the same machine, since two bars would fight over the same keys. If you really want that, run `ZERO_NESTED=1 zero`.

## Where are the logs?

Next to the socket: `$XDG_RUNTIME_DIR/zero/default.sock.log` (`%LOCALAPPDATA%\Temp\zero\default.sock.log` on Windows).

## My terminal looks wrong

<kbd>⌃B</kbd> <kbd>r</kbd> redraws the screen.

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
