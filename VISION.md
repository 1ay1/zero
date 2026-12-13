# zero — vision

> **Resume your work from anywhere, any time — in your own terminal, as if
> zero weren't there.**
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
| **Native**   | inline, it *feels* like no multiplexer is running at all |

Every multiplexer so far makes you choose. tmux, screen and zellij give you
tabs and persistence but repaint your programs into a grid of their own:
your terminal's scrollback, search, selection, reflow and images stop being
yours. dtach, abduco and shpool keep the terminal native but give you no
tabs, no overview and nothing to come back to on screen. zero refuses the
trade: **persistence and tabs, with the terminal left completely native.**
That is the product. Everything else is in service of it.

---

## 2. Inline: your terminal, with tabs that never die

Inline is the default and the point. The bar for it is simple to state and
hard to meet:

> **The invisible test.** Take a screenshot of a terminal where you worked
> in zero, and one where you did the same work without it. Remove zero's
> one-line tab bar. The two must be indistinguishable — on screen, in the
> scrollback, in what selection copies, in what search finds, after a
> resize, after you leave.

What that means, precisely:

1. **Bytes go straight through.** A program's output reaches your terminal
   as the program wrote it. zero holds back only what would break the
   promise — modes that change what keys and the mouse send, queries the
   server already answered, and moves that would land on the bar row — and
   never re-renders, re-wraps or re-colours a program's output.
2. **The scrollback is the terminal's, and it's the real thing.** Output
   scrolls into your terminal's own history: native wheel, native search,
   native selection and copy, clickable links, inline images, ligatures,
   your font. Resize and the terminal reflows it itself. There is no "copy
   mode" to learn, because there is nothing to copy *out of*.
3. **One line of footprint.** zero's whole inline presence is the tab bar,
   right under your prompt like a status line in a shell. It follows the
   output down and pins to the bottom row when the screen is full. It
   never enters the scrollback. Nothing else of zero's is on screen unless
   you ask for it (⌃B, a click).
4. **Nothing is ever cleared.** Not the screen you had before zero, not a
   line of scrollback — not on start, not on a tab switch, not on a resize,
   not on leaving. zero only ever adds.
5. **Your scrollback reads like your day.** Switching tabs continues the
   terminal's history with the other tab's screen under a quiet divider
   (`── api ──`), so scrolling up is a faithful journal of what you saw, in
   the order you saw it — and the tab you came from is still there to
   scroll back to, natively. (One seam, on purpose: a tab whose history is
   megabytes of a full-screen program's redraws comes in as its newest
   ~2 MB, under a line saying the rest is in zero's history view. Making
   you wait minutes for every byte would break the promise worse.)
6. **Leaving looks like you were never in anything.** Detach, and the
   prompt of your own shell appears right under the last output, the bar
   gone, the scrollback intact. Come back, and the tab's screen is there
   again under it, continuing the same scrollback.
7. **Full-screen programs are native too.** vim, htop, less use the
   terminal's own alternate screen; leaving them gives back the shell's
   screen and scrollback exactly as the terminal would without zero.
8. **The mouse works like a native app's, and the wheel is the terminal's.**
   The bar answers a click or a hover at any time, a drag selects and
   copies, a program that wants the mouse gets it -- and the wheel scrolls
   the terminal's own history on every terminal, with no configuration
   (handed over natively, and taken back the moment you type, click back in
   or stop). Shift+drag is always the terminal's own selection. Only the
   prefix key is ever zero's. (How, and where it still shows its seams:
   [docs/inline-mouse.md](docs/inline-mouse.md).)
9. **No added latency you can feel.** Passthrough is a copy, not a frame:
   typing and output are as immediate as without zero, and a burst of
   output (`cat` of a big file, a build) streams at the terminal's speed.

Where a terminal can't give zero something it needs, zero degrades to
something still native — never to a repainted grid.

Fullscreen mode exists for those who want tmux's model (zero owns the whole
window, and gives it back exactly as it was on leaving). It is a choice,
never a fallback, and nothing in inline mode may get worse to serve it.

---

## 3. The model: windows and tabs. That's all.

- A **window** is a named workspace you come back to. `zero` in any
  terminal opens the window you used last — even one another terminal
  shows too; both see it live, and the tab keeps the size of the one you
  used last. `zero work` opens the window called *work*; the map makes new
  ones.
- A window has **tabs**; a window has at least one tab.
- A tab contains one or more **frames**, and each frame runs its own
  shell. One frame is all most tabs ever have -- it never needs
  explaining until you split.
- Windows and shells **outlive the terminal**. Closing the terminal is the
  same as detaching: nothing stops. Closing a frame ends its shell;
  closing a tab ends its shells.

There are no sessions, layouts, clients, servers or sockets
in anything a user reads. If a word isn't *window*, *tab* or (once you've
split) *frame*, a message must say what happened in those terms
instead.

---

## 4. Laws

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

### Law 3 — Inline is native

Inline passes the invisible test (§2). Program output goes straight to your
terminal; its scrollback, search, selection, links, images, ligatures and
reflow stay native. zero draws one line — the tab bar — never puts it in
the scrollback, never clears anything, and only fills your terminal screen when
you ask (zooming a preview, fullscreen mode, frames side by side), giving it back exactly
as it was.

Out of the box, with no configuration, on every terminal: the bar is
clickable at any time, the wheel scrolls the terminal's own scrollback, and
the mouse is never stuck with either side -- a key, a click back into the
window or a pause in scrolling always brings it back to zero.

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
Settings exist for taste (accent, prefix, the bar), never to make
something work. The config file (`zero.vibe`) is optional, readable,
hot-reloaded, and a mistake in it never costs you your settings.

### Law 6 — Fast enough to forget

Keystroke round trip around a tenth of a millisecond, well under a frame.
Opening the menu, switching tabs and resuming a window are instant on a
local machine and one round trip over ssh; a tab with a huge history opens
as fast as a small one. A restart of zero itself has you typing again in
tens of milliseconds. zero never makes you wait for it.

---

## 5. The experience, moment by moment

**Starting.** `zero` → the window you used last, from any terminal, or a
new one. `zero work` → the window called *work* (made if needed). A bare
`zero` with other windows waiting offers them.

**Working.** You are in your terminal — the same one, scrolling and
selecting and searching as it always has — with a one-line bar under your
prompt: `⚡ work ▾  1 api  2 logs •  ＋`. Tabs say what they run and how it
went (✓ ✗ ◌ !). Click, drag, middle-click like a browser. Scroll up and
you are in your terminal's own history, not zero's. Tabs say how a command
went in bash, zsh and fish with nothing set up: zero adds the hooks to the
shells it starts, and your dotfiles stay yours.

**Finding.** ⌃B s (or a click on ⚡) drops the menu from the bar: every
window, tab and frame, the selected one previewed live. `/` finds anything —
a window, a tab by name, program, folder or title, an action, a setting.
↵ goes there. One menu, the same inline, fullscreen and split.

**Leaving.** Close the terminal, or ⌃B d. Nothing stops. Your terminal is
as it was.

**Coming back.** Anywhere: `zero` here, `ssh host` then `zero` there. You
land in the same window and the same tab. zero doesn't reimplement ssh:
any client works, and mosh covers a link that keeps dropping.

**Disaster.** zero's server crashes → your terminal restarts it and you're
back in the same window. The machine reboots → `zero` brings every window
back, each tab a fresh shell in its folder under its old output.

---

## 6. Taste

- **Calm.** One line inline. Colour carries meaning (state, focus), not
  decoration. Motion is short and can be turned off.
- **Honest.** The preview is the real screen. A tab's state is what it is.
  zero never pretends something worked.
- **Yours.** One look that sits well in any terminal, and your terminal's
  own colours, font, scrollback and wheel are never overridden for programs.
- **Learnable in a minute.** ⌃B shows the keys. The mouse does everything.
  Nothing needs the manual.

---

## 7. Not zero

- A screen inside your screen. Inline, zero never repaints your programs
  into a box of its own.
- A tiling window manager. Frames exist; layouts as a hobby don't.
- A scripting platform. Plain commands (`zero ls`, `zero new -d`, `zero
  close`) cover automation; there is no plugin API to learn.
- A terminal emulator. zero runs in yours and leaves it in charge.
- A remote-access product. ssh is the transport; zero makes it pleasant and
  durable, not proprietary.

---

## 8. How we keep it true

- Every law above has e2e tests that drive the real binary in a pty against
  a real terminal model (`tests/e2e.cpp`) — including killing programs,
  killing zero, killing the server, a cold start with every process gone
  (as after a reboot), a 40-column phone over ssh, and checking the
  terminal afterwards. CI runs them on every push.
- The invisible test is a test: inline sections check the terminal's own
  scrollback holds the output (and never the bar), that opening the menu,
  switching tabs, resizing and leaving clear nothing, that the bar answers
  the mouse with nothing pressed first, that the wheel hands the mouse to
  the terminal and every way back returns it, that images reach the
  terminal untouched (answered once, by the terminal), that plain output
  passes byte for byte however it's split, and that a flood of output is no
  slower through zero than without it.
- A bug report that breaks a law is the top priority, ahead of features.
- New features answer, in their PR: *which part of the promise does this
  serve, and which law could it break?*
