# The inline mouse: making it feel real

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

## 3. The trick, as built (v0.2)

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

Its cost: one line of terminal config. zero offers to write it (✦ Settings →
Mouse & scrolling → Set up), once, with a backup.

### 3b. Every other terminal: the hand-off ("lending")

1. zero holds the mouse.
2. A wheel tick arrives. zero **turns mouse reporting off** (`lend_mouse`):
   from now on the terminal's own wheel scrolls its own scrollback.
   Before letting go it turns on focus reports (DEC 1004).
3. zero takes the mouse back (`take_mouse`) on the first of:
   - **a key** — you're typing again, the terminal snaps to the bottom;
   - **focus-in** — a click back into the window from elsewhere;
   - **a timer** — `kLendFirst` = 1.2 s. If a wheel tick comes within
     `kStillScrolling` = 0.8 s of taking it back, you were still scrolling:
     the next lend doubles, up to `kLendMax` = 6 s.

Shift+drag is always the terminal's (zero passes it on untouched).

### 3c. Settings

`Mouse = auto` (default) is all of the above. `Mouse = terminal` leaves the
terminal the mouse while zero is idle; zero takes it only while you use it
(⌃B, the menu). `Wheel = zero` swaps the terminal's scrollback for zero's
own history view (selection, links, search inside it).

---

## 4. Where the seams still show

Honest list, worst first. On kitty/WezTerm-with-setup, none of these apply.

| # | Seam | Why | Felt as |
|---|------|-----|---------|
| S1 | **The first wheel tick is swallowed.** | zero had the mouse, so the tick came to zero; it can't hand it back to the terminal. | You turn the wheel, nothing moves for one notch. |
| S2 | **A click during a lend goes to the terminal.** | zero isn't listening; a click inside the already-focused window sends no focus report. | You scroll, then click a tab: nothing. Second click works (after the timer). |
| S3 | **Long scrolls stutter.** | The timer is blind: zero sees no ticks while lent, so it takes the mouse back mid-scroll, swallows a tick (S1 again), lends again. Doubling softens it, doesn't remove it. | A hitch every 1.2 s, then 2.4, … |
| S4 | **Hover dies during a lend.** | No motion reports. | The bar stops reacting to the pointer for a moment. |
| S5 | **zero can't know where the terminal's view is.** | No terminal reports its scroll position in band (except what kitty/WezTerm let us track). | zero can't take the mouse back "when you reach the bottom". |
| S6 | **Setup is needed for the perfect path.** | kitty/WezTerm require their config to allow it. | Violates law 5 unless we make the fallback indistinguishable. |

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

- **Ask, don't configure.** Probe once per terminal (XTVERSION, already
  done) and use the in-band scroll where the terminal allows it *without*
  config. Track which terminals gain such a mechanism; add each one the day
  it ships.
- **Upstream the missing primitive.** The real fix is a terminal feature:
  either *"report buttons but not the wheel"* (a new DECSET), or *"scroll
  your viewport by N"* (an escape, permission-free for the foreground
  program). Write the proposal, with zero as the reference client, to kitty,
  Ghostty, foot, WezTerm and VTE. One terminal shipping it makes that
  terminal perfect for zero with no config at all.

### 5.4 Prove it (§7)

No seam is "fixed" until a test that drives the real binary fails before
and passes after.

---

## 6. Rules for anyone touching this code

- The mouse state machine lives in `src/client/program.cpp`:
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
  back; leaving gives it back;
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
