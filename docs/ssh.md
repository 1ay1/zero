---
title: ssh
seo_title: Persistent terminal sessions over ssh with zero
description: "Run zero on a remote machine: ssh there and type zero. Your windows and shells live on that machine and outlast the connection, so a dropped network loses nothing."
section: Guide
order: 80
---

# ssh

Your windows live on the machine that runs them. To reach them, ssh there and type `zero`:

```sh
ssh box
zero            # the window you used last, on the tab it was on
zero work       # or the window called "work"
```

zero needs nothing special from ssh: any client works, including a phone (Blink, Termius). Install zero on the other machine once, as on this one: see [Install](install.md).

## When the connection drops

Nothing on `box` stops: the shells, the programs, the window. Reconnect and type `zero`, and you're back on the same tab with its output. For a link that drops often (a train, a phone), `mosh box` reconnects by itself; run `zero` inside it as usual.

To come back without typing `zero`, have ssh start it:

```sh
ssh -t box zero
```

## zero inside zero

If this terminal is already in zero and you ssh to a machine running zero too, the prefix goes to the inner one, and its tab on the outer bar shows `⇄`. Press the prefix twice to reach the outer zero. If the connection drops before the inner zero can say goodbye, the mark clears by itself a moment after your own shell is back. On the same machine zero refuses to start inside itself, since two bars would fight over the same keys; set `ZERO_NESTED=1` if you really want that.
