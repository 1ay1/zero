# zero — vision

> **Resume your work from anywhere, any time.**
> Two things to learn — *windows* and *tabs* — and nothing else in the way.

This document is the yardstick. A feature, a default, a message or a key
that doesn't serve it doesn't ship; one that fights it is a bug.

---

## 1. The promise

You sit down at any terminal — your laptop, a different laptop, a phone over
ssh, a machine you just rebooted — type `zero`, and you are back where you
were: the same windows, the same tabs, the same folders, the same output on
screen, the same program still running. Nothing to set up first, nothing to
remember, nothing to repair afterwards.

Five words carry it:

| Word         | Means |
|--------------|-------|
| **Anywhere** | any terminal, any machine you can ssh to, a phone |
| **Any time** | after closing the terminal, a dropped connection, a crash, a reboot |
| **Resume**   | the exact place: window, tab, folder, output, running program |
| **Simple**   | windows and tabs; one key (⌃B) and the mouse; no config required |
| **Yours**    | your terminal stays your terminal: its scrollback, keys, mouse, look |

---

## 2. The model: windows and tabs. That's all.

- A **window** is what you see in one terminal. Run `zero` in another
  terminal and you get another window — like a browser's "new window".
- A **tab** is one shell (or program) in a window. Tabs belong to windows;
  a window has at least one.
- Windows and tabs **outlive the terminal**. Closing the terminal is the
  same as detaching: nothing stops.

There are no sessions, panes-as-a-concept-you-must-learn, layouts, buffers,
clients, servers or sockets in anything a user reads. (Panes exist — split a
tab when you want two shells side by side — but they live *inside* a tab and
never ask to be understood.) If a word isn't *window* or *tab*, a message
must say what happened in those terms instead.

---

## 3. Laws

These are non-negotiable. Each has an automated test that proves it, and a
change that breaks one is reverted, not argued.

### Law 1 — Nothing is ever lost

1. Closing the terminal, detaching, a dropped network, `kill -9` of zero's
   server: every window and tab survives, running.
2. A reboot: every window and tab comes back — name, folder, command, and
   the last lines of output — as fresh shells in the same place.
3. Your terminal's own scrollback and screen from *before* zero are never
   cleared. zero adds to them; it never erases them.
4. A crash of zero's client leaves your windows running and your terminal
   usable.

### Law 2 — Your terminal is left exactly as zero found it

Whatever happens — a clean detach, closing the last tab, a program inside
zero that dies mid-way, zero killed or crashing — when zero is gone:

1. **Every key works as before.** ⌃Q, ⌃S, ⌃C, ⌃Z, Esc, arrows, the keypad:
   no kitty keyboard flags, no `modifyOtherKeys`, no application cursor or
   keypad mode, no bracketed paste left on. The tty's line discipline
   (echo, signals, flow control) is restored.
2. **The mouse is the terminal's**: no reporting mode left on, no stray
   reports typed into your shell.
3. **The screen is normal**: main screen, no scroll region, default colours,
   cursor visible in its default shape, synchronized output off.

While zero runs, the same law holds *between* programs: a program's keyboard
and mouse modes last as long as that program's screen does. Switching tabs,
or a program dying without cleaning up, never leaves the next one — or your
shell — with keys that send escape codes.

How: zero owns every mode that changes what the terminal sends. Programs'
requests are tracked in a mirror, per screen; the terminal is only ever told
the *state in effect now* (never a stack push it would have to pop), and is
reset on every way out — including fatal signals.

### Law 3 — Native first

Inline (the default), program output goes straight to your terminal. Your
terminal's scrollback, search, selection, links, images, ligatures and
reflow stay native. zero draws one line — the tab bar — and only takes the
whole window when you ask (zooming a preview, fullscreen mode, panes).

Out of the box, with no configuration, on every terminal: the wheel scrolls
the terminal's own scrollback, selection is the terminal's own, and zero
takes the mouse only while you are using zero (⌃B, the menu, a program that
asked for it).

### Law 4 — Never stuck, never surprised

1. Every state has a visible way out, and **Esc always backs out** one step.
2. Every key zero takes is shown where you need it (⌃B shows them all on the
   bar). Every keyboard action has a mouse equivalent and vice versa.
3. zero never steals a key a program needs: only the prefix is zero's, and
   pressing it twice sends it on.
4. A message says what happened and what to do, in window/tab words —
   never an errno, a socket path or a stack trace.

### Law 5 — Zero config

Every default is the right one for someone who never opens the settings.
Settings exist for taste (theme, accent, prefix, clock), never to make
something work. The config file (`zero.vibe`) is optional, readable,
hot-reloaded, and a mistake in it never costs you your settings.

### Law 6 — Fast enough to forget

Keystroke round trip well under a frame (~60 µs measured). Opening the menu,
switching tabs and resuming a window are instant on a local machine and one
round trip over ssh. zero never makes you wait for it.

---

## 4. The experience, moment by moment

**Starting.** `zero` → the window you last used here, or a new one. `zero
work` → the window called *work* (made if needed). A bare `zero` with other
windows waiting offers them.

**Working.** You are in your terminal, with a one-line bar under your
prompt: `⚡ work ▾  1 api  2 logs •  ＋`. Tabs say what they run and how it
went (✓ ✗ ◌ !). Click, drag, middle-click like a browser.

**Finding.** ⌃B (or a click on ⚡) drops the menu from the bar: every window
and tab, with live previews. `/` finds anything — a window, a tab by name,
program, folder or title, an action, a setting. Space zooms: a tab fills the
window real size; a window shows all its tabs as live cards the arrow keys
walk.

**Leaving.** Close the terminal, or ⌃B d. Nothing stops. Your terminal is
as it was.

**Coming back.** Anywhere: `zero` locally, `zero ssh host` remotely (zero
installs itself there if needed; `zero ssh` alone picks from where you've
been). You land in the same window and the same tab. A dropped connection
reconnects by itself, into the tab you were in.

**Disaster.** zero's server crashes → your terminal restarts it and you're
back in the same window. The machine reboots → `zero` brings every window
back, each tab a fresh shell in its folder under its old output.

---

## 5. Taste

- **Calm.** One line inline. Colour carries meaning (state, focus), not
  decoration. Motion is short and can be turned off.
- **Honest.** The preview is the real screen. A tab's state is what it is.
  zero never pretends something worked.
- **Yours.** 600+ themes, but the default looks good everywhere and your
  terminal's own colours and font are never overridden for programs.
- **Learnable in a minute.** ⌃B shows the keys. The mouse does everything.
  Nothing needs the manual.

---

## 6. Not zero

- A tiling window manager. Panes exist; layouts as a hobby don't.
- A scripting platform. Plain commands (`zero ls`, `zero new -d`, `zero
  close`) cover automation; there is no plugin API to learn.
- A terminal emulator. zero runs in yours and leaves it in charge.
- A remote-access product. ssh is the transport; zero makes it pleasant and
  durable, not proprietary.

---

## 7. How we keep it true

- Every law above has e2e tests that drive the real binary in a pty against
  a real terminal model (`tests/e2e.cpp`) — including killing programs,
  killing zero, killing the server, and checking the terminal afterwards.
- A bug report that breaks a law is the top priority, ahead of features.
- New features answer, in their PR: *which part of the promise does this
  serve, and which law could it break?*
