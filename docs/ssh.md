---
title: ssh
description: Open windows on other machines, and get back to them after a dropped connection.
section: Guide
order: 80
---

# ssh

Your windows live on the machine that runs them. ssh is how you reach them.

![On your laptop, zero ssh box connects to box, installing zero there if it's missing. The window work lives on box, run by its zero server. When the connection drops, the bar says connection lost, reconnecting; the window on box never stops, and you come back to the same window and tab.](diagrams/ssh.svg)

```sh
zero ssh box          # your window on box
zero ssh me@box work  # the window called "work" on box
zero ssh              # pick from the machines you've been to
```

## Installing on the other end

`zero ssh` finds zero on the host. If it isn't there and the host is the same kind of machine (OS and architecture), it copies this zero binary over; otherwise the host fetches the release built for it (a Mac reaching a Linux server, an x86_64 laptop reaching an ARM box). Pass `--no-install` to stop that. Release binaries need nothing installed beside them, so they run on any Linux, or any macOS 15 or later, of their architecture.

`ZERO_SSH` sets the ssh command zero runs (default `ssh`).

## The machine picker

`zero ssh` with no host lists the machines you've been to, newest first, with the window you used. <kbd>↵</kbd> or a click and you're back.

## When the connection drops

Wifi changes, the laptop sleeps. zero puts your terminal back in order and shows:

```
⚡ work@box ⠋ connection lost · reconnecting in 3s
```

It keeps trying. <kbd>↵</kbd> tries now, <kbd>esc</kbd> stops. When the host answers, you land in the same window and tab you were in, even if you switched tabs after connecting. The window never stopped running.

## zero inside zero

ssh into a machine that runs zero, and the prefix goes to the inner zero. Its tab shows ⇄. Press the prefix twice for the outer one.

To give the remote end a different prefix: `zero ssh -p a box`.

zero refuses to start inside one of its own tabs on the same machine, since two bars would fight over the same keys. If you really want that, run `ZERO_NESTED=1 zero`.

## Remote windows in the menu

The windows menu (<kbd>⌃B</kbd> <kbd>s</kbd>) lists the machines you've been to next to your own windows, with what's running there, such as `⇄ box  4 windows`. zero asks over ssh in the background as the menu opens and never prompts. Click a window, or find it with <kbd>/</kbd>, and this terminal goes there. Your local windows keep running; `zero` brings you back.

## From a phone

Any ssh app (Blink, Termius) and `zero` gets you the same windows. The menu works by touch.
