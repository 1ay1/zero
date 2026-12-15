---
title: "Proposal: passive mouse tracking"
seo_title: Passive mouse tracking proposal (DECSET 2029) for terminals
description: A proposal to terminal emulator maintainers for passive mouse tracking (DECSET 2029), from the zero project: what it is, why it is needed and how it would work.
section: Design notes
order: 150
---

# Proposal: passive mouse tracking (DECSET 2029) for primary-screen apps

*For terminal emulator maintainers. From the zero project
(github.com/1ay1/zero), a terminal multiplexer that keeps your terminal's
native scrollback. Ready to adapt into an issue or PR description.*

## The ask

Implement **passive mouse tracking**, `CSI ? 2029 h` / `l`, as specified by
Contour: <https://github.com/contour-terminal/vt-extensions/blob/master/passive-mouse-tracking.md>.

While it is set, report mouse buttons and motion to the application in SGR
(`CSI < b ; x ; y M/m`), **but keep doing what the terminal does without
mouse tracking**: the wheel scrolls the viewport through scrollback, and
drag still selects text. Optionally add the 4th SGR field the spec
defines (`;1` when the terminal itself acted on the event, e.g. selection).

Detection is `DECRQM` (`CSI ? 2029 $ p` → `CSI ? 2029 ; 1|2 $ y`), so an
application can use it where it exists and fall back everywhere else.

## Why it's needed

Mouse reporting today is all or nothing. As soon as an application turns on
mode 1000/1002/1003, the terminal hands it every button — the wheel too —
and stops scrolling its own scrollback. That is right for full-screen apps
on the alternate screen. It is wrong for **primary-screen** applications,
which have the terminal's scrollback right above them and want to keep it:

- **inline multiplexers** (zero): a clickable tab bar under your prompt,
  while the wheel scrolls your terminal's real history;
- **shells and line editors**: click to move the cursor, hover a command for
  its output, without breaking wheel scrolling and selection;
- **inline TUIs** (progress, pickers, agents' REPLs): clickable widgets that
  don't steal the wheel.

Today each of these either gives up the mouse or gives up native scrollback.
Workarounds are fragile: zero turns mouse reporting off on the first wheel
tick and back on after a timeout — the first tick is lost, a click right
after scrolling can go missing, and long scrolls hitch. (Details:
<https://github.com/1ay1/zero/blob/main/docs/inline-mouse.md>.)

## Implementation notes

It's small: one mode flag that changes two decisions the terminal already
makes.

1. **Wheel**: if 2029 is set, do the non-tracking action (scroll the
   viewport) instead of reporting — i.e. treat the wheel as if tracking were
   off. (Report it as well if you like; the spec allows the app to ignore it.)
2. **Left-drag**: if 2029 is set, start the terminal's own selection as if
   tracking were off, and still report the press/release (with `;1` if you
   implement the 4th field).
3. **Setting 2029** implies SGR encoding (1006) and button-event tracking
   (1002); `CSI ? 2029 ; 1003 h` adds motion. **Resetting 2029** clears every
   mouse mode and encoding.
4. **Coordinates** are always relative to the live screen, also while the
   viewport is scrolled back (the app has no notion of the viewport).
5. **RIS / DECSTR** reset it.

## Test vectors

```
send:   CSI ? 2029 $ p            expect: CSI ? 2029 ; 2 $ y   (supported, reset)
send:   CSI ? 2029 ; 1003 h
user:   click at col 5, row 3    expect app gets: CSI < 0 ; 5 ; 3 M   then  CSI < 0 ; 5 ; 3 m
user:   wheel up                 expect: viewport scrolls back; (no report, or a report the app may ignore)
user:   drag across text         expect: native selection; press/release reported (;1 if the 4th field is implemented)
send:   CSI ? 2029 l             expect: no more reports; DECRQM 1006 / 1003 now reset
```

## Status

| Terminal | 2029 |
|---|---|
| Contour | shipped |
| zero (as a client) | uses it when DECRQM says so; falls back otherwise |
| kitty, Ghostty, foot, WezTerm, VTE, Alacritty, iTerm2, Windows Terminal, Konsole, xterm.js | not yet |

zero is a working reference client: run it in a terminal that implements
2029 and the tab bar answers clicks while the wheel stays native, with no
configuration.
