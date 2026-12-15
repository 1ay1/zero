---
title: The inline mouse
seo_title: Sharing the mouse with your terminal in zero's inline mode
description: How zero shares the mouse with your terminal while it runs inline, so the wheel, selection and clicks stay yours, and how that works in kitty, WezTerm and others.
section: Design notes
order: 115
---

# The inline mouse: making it feel real

> **Update:** the kitty / WezTerm path (§3a: zero scrolling their view after
> you edited their config) is gone. It needed setup on two terminals only and
> wrote into your terminal's config; lending the mouse (§3b) works on every
> terminal with nothing to set up, so it's the one path now, and the passive
> tracking proposal (2029) is how the last gap should close.

> Inline, zero must feel like **no multiplexer is running** — your terminal,
> its own scrollback, its own wheel, its own selection — while zero's tab bar
> answers the mouse like any native app. This doc is the problem, the trick,
> where the trick still shows its seams, and how we close them.

Read with [VISION.md](../VISION.md) (§2, the invisible test; law 3).

---

## 1. The problem, precisely

Two things must be true at once, on every terminal, with no configuration:

| We want                                   | Which needs                                  |
|-------------------------------------------|----------------------------------------------|
| **A.** The wheel scrolls the terminal's own scrollback (native: its scrollbar, search, smooth scrolling, its speed) | the terminal to **not** report the mouse |
| **B.** The bar answers clicks and hover; a drag selects; vim/htop get their clicks | the terminal to **report** the mouse |

And no terminal can give both. **Mouse reporting is all or nothing.** Once a
program turns on any mouse mode (1000, 1002, 1003, with SGR 1006), the
terminal sends *every* button — the wheel included — to the program and
stops scrolling its own view. There is no standard "report clicks but keep
the wheel" mode. kitty, Ghostty, VTE (GNOME Terminal, Tilix…), xterm, foot
and Alacritty all behave this way; Ghostty doesn't even let Shift release
the wheel (checked in its source).

tmux and zellij avoid the problem by not using the terminal's scrollback at
all: they draw their own and give you a copy mode. That is exactly the
trade zero exists to refuse.

So zero has to **fake the impossible**: hold the mouse, and still make the
wheel *be* the terminal's. Done well, you never notice. Done badly, you
notice every time — a click that does nothing, a scroll that stutters, a
wheel tick that goes missing. This doc is about doing it well.

---

## 2. What "feels real" means — the bar we hold it to

Each is measurable, and each will be an e2e check (§7).

1. **Clicks never miss.** Any click on the bar, the menu or a program that
   wants the mouse does what it would in a native app, *first time*, at any
   moment — including straight after scrolling.
2. **No lost wheel ticks.** Every tick scrolls. The first one too. A long
   scroll never stutters or pauses.
3. **Scrolling is the terminal's.** Its speed, smoothness, scrollbar,
   search-while-scrolled, its "jump to bottom on keypress" — unchanged.
4. **Selection is the terminal's when you want it.** Shift+drag always.
   (zero's own drag-select exists because it can copy across what the
   terminal can't see; it must copy the same text the terminal would.)
5. **Hover is alive.** The bar's hover, link underlines and the pointer
   shape track the pointer, except while the terminal itself is scrolling.
6. **Nothing leaks.** No mouse report ever reaches your shell as text, on any
   path out — detach, crash, `kill -9`, a dropped ssh link.
7. **No configuration.** All of the above with an empty `zero.vibe` and an
   untouched terminal config. Setting something up may make it *better*,
   never make it *work*.

---

## 3. The trick, as built (v0.3)

### 3.0 What the field has (research, 2026)

- **No standard way.** xterm's modes 1000/1002/1003 (+1006 SGR) take every
  button, wheel included. DECSET 1007 (alternate scroll) only turns the
  wheel into arrow keys on the *alternate* screen. Nothing standard lets an
  app take clicks and leave the terminal its scrollback.
- **Passive mouse tracking, DECSET 2029** (Contour's vt-extensions,
  `contour-terminal/vt-extensions/passive-mouse-tracking.md`): exactly the
  primitive zero needs -- the app gets clicks and motion in SGR (with a 4th
  field saying whether the terminal itself acted on it, e.g. a selection),
  while the wheel scrolls the viewport and selection stays native. Detected
  with DECRQM (`CSI ? 2029 $ p`). Shipped in **Contour**; nobody else yet.
- **kitty**: no such mode (its author points apps at OSC 133 click events
  for shells instead). Its remote control *can* scroll its window in band.
- **WezTerm**: a user var a few lines of Lua act on.
- **Ghostty, foot, VTE, Alacritty, iTerm2, Windows Terminal**: nothing in
  band; Shift bypasses mouse reporting for *selection* in most of them,
  never for the wheel in Ghostty.
- **The Linux console / old xterms**: no SGR (1006); the classic encoding
  only.

### 3.1 Per terminal, best first -- detected, never configured

At attach zero asks, in one round trip piggybacked on the cursor query it
makes anyway: XTVERSION (`CSI > 0 q`), DECRQM 2029 and DECRQM 1006. Then:

| Terminal | How zero holds the mouse | The wheel | Clicks during a scroll |
|---|---|---|---|
| supports **2029** (Contour, and any that ship it) | passive (`CSI ? 2029 ; 1003 h`) | the terminal's own, always -- nothing is ever lent | always zero's |
| **kitty / WezTerm**, set up | full | zero tells the terminal to scroll its view | always zero's |
| **everything else** (Ghostty, foot, VTE, Alacritty, iTerm2, xterm, Konsole, Windows Terminal, tmux) | full, cascading 1000→1002→1003 + SGR | lent to the terminal on the first tick | the first after a scroll is caught (3.3) |
| **no SGR** (Linux console, old xterm) | full, classic encoding (zero decodes `CSI M`) | as above | as above |

Passive is used only while zero has nothing of its own that needs the
wheel: the menu, zero's history view, frames, fullscreen mode, and
any program that asked for the mouse (vim, htop -- they want their wheel)
switch to a full hold, and back to passive the moment they're gone.

### 3.2 Cascading modes and both encodings: every terminal answers

zero asks for 1000, then 1002, then 1003 (each replaces the last), so a
terminal that doesn't know any-motion still keeps drags and one that knows
neither still sends clicks. It reads SGR and the classic encoding alike;
where SGR isn't there (DECRQM says so, or `TERM=linux`) it asks for the
classic one. Late answers to its questions are filtered, never typed.

### 3.3 The hand-off, where there's no better way

zero holds the mouse inline (any-motion + SGR) — that's what makes clicks
and hover work. The wheel is handled per terminal, best first:

### 3a. The terminal can be told to scroll itself (kitty, WezTerm)

zero keeps the mouse and turns each wheel tick into "scroll your own view by
3 lines", sent **in band** (so it works over ssh too):

- **kitty**: remote control `scroll-window`, allowed by one line in
  kitty.conf (`remote_control_password "" scroll-window`).
- **WezTerm**: a user var (`zero_scroll`) that a few lines of wezterm.lua act
  on.

This is the ideal: the terminal's own scrollback, natively rendered, and
zero never lets go of clicks. A click while scrolled back first returns the
view to live (as a keypress would) and is spent on that. zero counts how far
the view is scrolled (`native_up`) so it knows when you're back.

Its cost: one line of terminal config. zero offers to write it (◆ Settings →
Mouse & scrolling → Set up), once, with a backup.

### 3b. Every other terminal: the hand-off ("lending")

1. zero holds the mouse.
2. A wheel tick arrives. zero **turns mouse reporting off** (`lend_mouse`):
   from now on the terminal's own wheel scrolls its own scrollback.
   Before letting go it turns on focus reports (DEC 1004).
3. zero takes the mouse back (`take_mouse`) on the first of:
   - **a key** — you're typing again, the terminal snaps to the bottom;
   - **focus-in** — a click back into the window from elsewhere;
   - **a timer** whose length zero **learns from how you scroll**: it
     starts at 0.9 s; a scroll that outlasted it (a tick right after the
     timer took the mouse back) makes the next first lend 1.5× longer (up to
     2.5 s) and the lend in progress double (up to 6 s); scrolls that fit in
     one lend shorten it by ⅛ (down to 0.5 s). Short flicks get short
     lends -- clicks come back sooner; long reading scrolls stop hitching.
4. **A wheel-down with the view at the bottom isn't handed over.** When
   zero knows the terminal's view is at the bottom (since attach, or since
   you typed: terminals snap down on a key), there's nothing to scroll, so
   it keeps the mouse and the next click works. A second wheel-down within
   half a second is handed over anyway (a terminal that didn't snap down).
5. **A click cut in two is not lost**: if your press went to the terminal
   just before zero took the mouse back, its release arrives at zero alone;
   within half a second of the hand-back, zero treats that lone release on
   the bar as the click you meant (`orphan_release`). Later, it's the end of
   a selection drag of the terminal's, and ignored.

Shift+drag is always the terminal's (zero passes it on untouched).

### 3c. Settings

`Mouse = auto` (default) is all of the above. `Mouse = terminal` leaves the
terminal the mouse while zero is idle; zero takes it only while you use it
(⌃B, the menu). `Wheel = zero` swaps the terminal's scrollback for zero's
own history view (selection, links, search inside it).

---

## 4. Where the seams still show

Honest list, worst first. With **2029** or kitty/WezTerm-with-setup, none of
these apply; the rows below are the hand-off on every other terminal.

| # | Seam | Why | Felt as |
|---|------|-----|---------|
| S1 | **The first wheel tick is swallowed.** | zero had the mouse, so the tick came to zero; it can't hand it back to the terminal. | You turn the wheel, nothing moves for one notch. |
| S2 | **A click during a lend goes to the terminal.** | zero isn't listening; a click inside the already-focused window sends no focus report. | You scroll, then click a tab: nothing. Second click works (after the timer). |
| S3 | **Long scrolls stutter.** | The timer is blind: zero sees no ticks while lent, so it takes the mouse back mid-scroll, swallows a tick (S1 again), lends again. Doubling softens it, doesn't remove it. | A hitch every 1.2 s, then 2.4, … |
| S4 | **Hover dies during a lend.** | No motion reports. | The bar stops reacting to the pointer for a moment. |
| S5 | **zero can't know where the terminal's view is.** | No terminal reports its scroll position in band (except what kitty/WezTerm let us track). | zero can't take the mouse back "when you reach the bottom". |
| S6 | **Setup is needed for the perfect path.** | kitty/WezTerm require their config to allow it. | Violates law 5 unless we make the fallback indistinguishable. |
| S7 | **A press after scrolling lands on the wrong line.** | The terminal reports it on its scrolled view; zero's rows are the live screen. | Handled: until a key (the view's at the bottom again), a press over the text hands the mouse to the terminal instead of selecting (`view_unsure`); drag again and it's the terminal's own selection. |

---

## 5. Closing the seams — the plan

Ordered by how much each buys the feel.

### 5.1 Shrink the blind window (S2, S3, S4)

The timer is a guess; make it a better one and make every miss recoverable.

- **Adaptive lend from cadence.** Measure the gap between the ticks zero
  *does* see (the first of each lend, and the ones caught at recapture) and
  size the next lend to ~2× the observed cadence, clamped 300 ms–6 s. Fast
  flicks get short lends; slow reading scrolls get long ones.
- **Recapture on the edge of attention.** zero already gets focus-in.
  Also take the mouse back the instant *any* byte arrives from the terminal
  that isn't a key (a paste, a report), and when the program writes output
  while lent if your terminal is known to jump to the bottom on output.
- **Never waste a click (S2).** A click during a lend lands on the terminal,
  which (on most) clears any selection and nothing else. On recapture, if
  the pointer's first report is a *release* or a motion with button 1 held
  on the bar, treat it as the click that was meant. Cheap, and it turns the
  common "scroll, click a tab" into one click instead of two.

### 5.2 Don't lose the first tick (S1)

The tick is gone from the terminal's point of view, but zero knows exactly
what you meant: scroll up 3 lines. Options, best first:

- **Terminals that can be told (3a):** already solved.
- **Paint the first notch ourselves.** zero mirrors the screen and its own
  copy of recent history; for one frame it can repaint the program rows as
  "scrolled up 3", then hand off. The terminal's next tick takes over from
  the real scrollback. Risk: a visible jump if the two disagree — so only
  when zero's mirror provably matches the terminal's last rows (no foreign
  content above, no reflow since). Prototype behind a flag; ship only if the
  invisible test can't tell.
- **Otherwise accept it** and make sure it's only ever *one* tick per
  scroll gesture (5.1 makes that true).

### 5.3 Make the perfect path need no setup (S6)

- **Done: ask, don't configure.** DECRQM 2029 at attach; a terminal that
  has passive tracking gets it with nothing set up (3.1).
- **Upstream the missing primitive.** 2029 exists and is specified; what's
  missing is adoption. Propose it -- with zero as the reference client and
  the Contour spec as the text -- to kitty, Ghostty, foot, WezTerm, VTE and
  Alacritty. Each terminal that ships it becomes perfect for zero with no
  config, the day it ships. The text to send:
  [proposal-passive-mouse.md](proposal-passive-mouse.md).

### 5.4 Prove it (§7)

No seam is "fixed" until a test that drives the real binary fails before
and passes after.

---

## 6. Rules for anyone touching this code

- The mouse state machine lives in `src/client/program_mouse.cpp` and `program_input.cpp`:
  `holds_mouse`, `sync_mouse`, `lend_mouse`, `take_mouse`, `live_mouse`,
  `native_scroll`, `Client::update(Recapture)`. Keep it in one place.
- **Every way out restores the terminal's mouse**: detach, the last tab
  closing, `SIGTERM`, a fatal signal (`RawMode`'s handler), a dropped ssh
  link (`remote.cpp`). Turn reporting off, then drain in-flight reports
  (`sys::drain_reports`) so none land in the shell.
- Program mouse modes never reach the terminal: the mirror records them and
  zero re-encodes events for the program (`Outer::mouse_for_program`).
- Never add a setting to make the mouse *work*. Only for taste.

---

## 7. How we measure it

The e2e harness (`tests/e2e.cpp`) drives the real binary in a pty against a
real terminal model, and can play kitty and WezTerm. Today it checks:

- with no config, a click on the bar works first thing;
- a wheel tick hands the mouse over; a key, focus-in and a pause each take it
  back; a wheel-down at the bottom keeps it; a click cut in two by the
  hand-back still lands; leaving gives it back;
- a terminal with passive tracking (2029, played by the harness): zero holds
  passively, a tick changes nothing, a program wanting the mouse or the menu
  switch to a full hold and back, leaving turns 2029 off;
- a terminal without SGR (`TERM=linux`): the classic encoding, a click on
  the bar works, nothing leaks into the shell;
- answers that come late or out of order are never typed, and a late "yes"
  to passive tracking switches to it;
- kitty / WezTerm: ticks scroll the terminal's view and clicks keep working;
- no report bytes leak at exit, over a slow link, or split across reads.

To add, one per seam:

| Seam | Check |
|------|-------|
| S1 | count wheel ticks sent vs. lines the terminal scrolled, per gesture: ≤ 1 lost |
| S2 | scroll, then click a tab within 200 ms: the tab switches, first click |
| S3 | a 5 s steady scroll: lost ticks ≤ 1 for the whole gesture |
| S4 | hover returns within one frame of recapture |
| S6 | each supported terminal reaches the perfect path with an empty config |

When every row passes on every terminal we test against, the trick is
invisible — and that is the only definition of done.
