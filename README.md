# ⚡ zero

**Terminal windows and tabs that survive. Scrollback that's yours.**

zero gives your terminal tabs, like a browser's, and keeps them running when
you close the terminal. Unlike tmux and screen it doesn't repaint your
programs into a box: their output goes straight to your terminal, so
scrolling, search, selection, links, images and reflow all stay native.

```
$ zero            # a window here: the one you left, or a new one
$ zero work       # the window called "work" (created if needed)
$ zero ssh box    # the same on another machine (installs zero there if needed)
$ zero ssh        # pick from the machines you've been to
```

## Install

```sh
curl -fsSL https://raw.githubusercontent.com/1ay1/zero/main/install.sh | sh
```

One static binary for Linux (x86_64, aarch64) into `~/.local/bin` -- no
root, nothing else to install. `zero ssh host` puts it on other machines for
you. Building it yourself needs GCC 16 (C++26 reflection): `cmake --preset
release && cmake --build --preset release`.

What zero is for, and the rules it keeps: [VISION.md](VISION.md).

## From anywhere

Your windows live on the machine that runs them; ssh is how you reach them
from anywhere, and zero makes it pleasant:

- **`zero ssh host`** finds zero over there (or copies itself over) and
  opens your window. `zero ssh` alone lists the machines you've been to,
  newest first, with the window you used: ↵ or a click and you're back.
- **Connections drop; your work doesn't.** When wifi changes or the laptop
  sleeps, zero puts your terminal back in order, shows
  `⚡ work@box ⠋ connection lost · reconnecting in 3s`, and keeps trying
  (↵ now, esc to stop). When the host answers, you land in the same
  window and the same tab you were in -- even if you switched tabs after
  connecting. The window never stopped running.
- **Machines are in the menu, with their windows.** Next to your windows
  the ⚡ menu lists the machines you've been to, and -- asked over ssh in
  the background as the menu opens, never prompting -- what's running
  there: `⇄ box  4 windows`, each window under it with its tabs in the
  preview. Click one, or find it with `/`, and this terminal goes there,
  into that window.
  Your windows here keep running; `zero` brings you back. `zero ls` shows
  them too.
- **Even the server crashing is a non-event.** If zero's server dies while
  you're attached, your terminal restarts it, which brings every window
  back from what it saved, and you're in the same window again.
- From a phone: any ssh app (Blink, Termius) and `zero` gets you the same
  windows; the menu works by touch as it does by mouse.

## Windows and tabs

- A **window** is what you open in a terminal. Run `zero` in another
  terminal and you get another window, just like a browser's "new window".
- A window holds **tabs**, each its own shell. Tabs are named after what's
  running in them (`nvim`, `cargo`) or where they are (`api`), and you can
  rename them.
- **Detach** (or just close the terminal) and the window keeps running with
  all its tabs. `zero` brings it back; `zero ls` shows every window.
- **Even a reboot doesn't lose them.** zero saves your windows as they
  change (`~/.local/state/zero/state`, readable only by you): each tab's
  name, folder, command and its last 2000 lines. When the server starts
  again -- after a reboot, a crash, a `kill -9` -- every window comes back,
  each tab a fresh shell in the same folder under the output it had.
  (Running programs can't survive a reboot; your place in them does.)

The tab bar sits inline, right under your prompt, and pins to the bottom
once the screen is full. Everything works with the mouse:

- click a tab to switch, hover it for ✕, click ＋ for a new tab; drag tabs
  to reorder them, middle-click to close, double-click to rename
- a tab whose command finished while you were elsewhere shows ✓ (or ✗ if
  it failed) until you look; `!` is a bell, `•` new output, and a spinner
  `⠦` turns while output is arriving in a tab you're not looking at
- click the ⚡ window name (or ⌃B menu) for every window and tab. The tab
  you're on in the list fills the window behind it, real size and live, as
  if you'd switched to it; the list floats over the bottom as a card.
  Rename, close, new window, detach are on it too (on a small terminal it
  falls back to a list with a preview beside it). Each tab's row says what
  it last ran and how it went: `◌ cargo build 42s` (timer live),
  `✓ make`, `✗ make deploy`, `▣ nvim`, and its folder as `~/…/api`
- select a **window** in the menu and every tab of it shows at once, as
  live cards: each tab's real screen, its name and what it's doing on the
  top edge, its folder and `● live` on the bottom; the tab the window
  shows is ringed, the one under the mouse lifts. Click a card to go there.
  Too many to read? The rest are named on a `+N more` card. Windows on
  machines you `zero ssh` to show their tabs' last lines the same way
- click a preview (or press space) to **zoom**: the tab takes the whole
  window at its real size, with a header (`⚡ 2/5  work › api  ◌ cargo
  build 42s  ● live`), ‹ › handles at the edges and a dock of every tab
  along the bottom -- hover a chip to peek, click to flip, click again (or
  ↵) to go there; ↑↓ flip, esc goes back
- **zoom**: `␣` on a tab in the menu (or a click on its preview) shows
  it across the whole window, real size; `←→` flips through the tabs, `↵`
  goes there, `esc` comes back. `␣` on a *window* lays every tab of it
  out across the window as big live cards: the arrow keys walk them as
  they sit, `␣` looks closer at one (and `esc` comes back to the cards),
  `↵` opens it, `⇥` moves on to the next window. Inline, only the zoom
  takes the window; the menu itself drops down from the bar.
- **find anything**: `/` in the menu (or ⌃B /, or click ⌕ in its title) and
  type. Windows, tabs in any window (by name, program, folder or title),
  actions ("new tab", "detach") and every setting choice ("accent pink",
  "clock on") in one list; ↵ does it. Nothing matches? ↵ opens a new
  window by that name
- **✦ Settings** (in the menu, or `⌃B o`): a page per section -- General,
  Look, Tab bar, Mouse & scrolling, Tabs, Notifications -- in a sidebar
  (⇥ or a click moves between them; each counts what you've changed).
  Every setting is a card with its choices and what it does: click one,
  or ←→ / 1-9, and it applies at once and is saved. A changed setting is
  marked ● with a ↺ to put the default back (⌫ does it too), and
  ✎ Edit zero.vibe (`e`) opens the file in your `$EDITOR` in a new tab.
  Mouse & scrolling says how the wheel works in *this* terminal, with a
  button to make it native (below).
  `/` finds any setting too ("accent pink", "clock on", "theme nord").
- **Themes**: zero's own (Catppuccin Mocha) or any of the 615 schemes
  [maya](https://github.com/1ay1/maya) ships -- Gruvbox, Nord, Dracula,
  Tokyo Night, Rosé Pine, Solarized, every Catppuccin, light ones too.
  Settings → Theme, ↵ opens the gallery: type to filter, and as you move
  through it zero *wears* each one (bar, menu, everything) while a
  specimen shows a shell session in that scheme's own colours. ↵ keeps
  it, esc puts yours back. Changes cross-fade rather than flash (Motion
  off: instantly). Each scheme is derived into zero's shape -- three
  receding grounds, a ramp of greys, eight accents nudged until they read
  -- so a light theme gets a light UI with the same depth.

## The config file

Settings live in `~/.config/zero/zero.vibe`, in
[VIBE](https://github.com/1ay1/vibe) -- named blocks, plain words, no
quoting, comments anywhere. zero writes it with every choice explained:

```vibe
look {
  # Theme: zero | catppuccin-latte | dracula | gruvbox-dark | nord | ... (616 in all)
  theme gruvbox-dark
  # Accent: mauve | blue | teal | green | peach | pink | red | lavender
  accent teal
  # Motion: on | off
  motion on
}

mouse {
  # Wheel (inline): terminal | zero
  wheel terminal
}
```

Edit it anywhere -- your editor, another machine's dotfiles -- and every
running zero applies it the moment you save, no restart, saying what
changed. A typo is named (`bar.colck: no such setting`, `look.accent:
'pinkk' isn't one of mauve | blue | ...`) and the rest still applies; a
file that doesn't parse at all keeps the last good settings and says the
line. The settings page shows the same. (The old `settings` file is read
once and carried over.)

## The mouse

**Out of the box, inline, the mouse is your terminal's** -- on every
terminal, nothing to set up. Mouse reporting is all or nothing (whoever
takes clicks takes the wheel too), so zero doesn't hold the mouse when it
has nothing to click: the wheel scrolls your terminal's own scrollback,
drag selects with its own selection, links open as it opens them. zero
takes the mouse only while you use it, and gives it straight back:

- **⌃B** -- the bar turns into its keys, every one clickable
- **the menu** (⌃B s) -- everything by mouse
- **a program that asks for it** -- vim, htop, a TUI: it gets its clicks
  and wheel through zero, until it lets go
- **fullscreen, panes, zero's own history view** -- zero's screen, zero's mouse

Settings → Mouse = **zero** holds it all the time instead (the bar
clickable any time, zero's selection and links below); kitty and WezTerm
can keep native scrolling even then (below). Mouse = **terminal** never
takes it but for the open menu. When zero holds the mouse, it does what
your terminal would, plus a little:

- **select**: drag; double click a word, triple click a line (all of it,
  even where it wrapped); alt+drag a block; shift+click extends, and
  shift+arrows move its ends from the keyboard (↵ copies). It copies
  with OSC 52, so it reaches your clipboard over ssh too. A plain click is
  a click, never a one-character copy. A selection stays on its text as
  output scrolls it up, and ends when that text changes
- **paste**: middle click pastes what zero copied (bracketed when the
  program wants it)
- **links**: an OSC 8 hyperlink or a URL in the text underlines under the
  pointer -- in scrollback too, hyperlinks included; ctrl+click opens it (`xdg-open` / `open`, or `ZERO_OPENER`;
  over ssh it's copied instead). Only web, file and mail links are opened
- **the pointer** changes shape: an I-beam over text, a hand over links and
  the bar, a grabbing hand while you drag a tab (OSC 22: kitty, foot,
  Ghostty, WezTerm, xterm)
- **robust**: a release that never arrives (let go outside the window, a
  terminal that drops one) ends the drag cleanly; zero's highlight never
  ends up in your terminal's scrollback
- the **wheel** over the bar flips tabs; over a program that uses the mouse
  it's the program's; over `less` or `man` it's arrow keys; otherwise it
  scrolls back (below)

## Scrollback

Inline, zero is an inline app and nothing more: it starts right under
your prompt, below whatever was on screen (a neofetch, the last command),
and **never clears your terminal or its scrollback**. What was there
scrolls up into the terminal's own scrollback as output comes, like with
any program. Switching tabs appends the tab under a dim `── name ──`
line -- only what you haven't seen of it -- instead of wiping anything;
the scrollback simply reads in the order you saw things. (Fullscreen mode
uses its own alternate screen, so there's nothing of yours to keep.)

Inline, every line goes to your terminal's own scrollback, so its
scrollbar, Shift+PgUp, search and the wheel are all native.

**The wheel and your terminal's own scrollback.** Out of the box zero
holds the mouse inline, so the bar answers a click or a hover at any
time, a drag selects and copies, and programs that want the mouse get it
-- and the wheel is still your terminal's own scrollback. No terminal lets
a program take clicks and leave it the wheel (mouse reporting is all or
nothing; kitty, Ghostty, VTE, xterm, foot and Alacritty all swallow the
wheel in every mouse mode), so zero does the best each terminal allows.
Shift+drag is always your terminal's own selection. (Mouse = terminal
instead leaves the terminal the mouse while zero is idle; the bar is then
clickable after ⌃B.)

- **kitty and WezTerm -- native, and clicks keep working.** Both can be
  told, in band (so over ssh too), to scroll their own view. zero keeps
  the mouse and turns each wheel tick into that: kitty's or WezTerm's real
  scrollback moves, and a click -- or any key -- brings you to the
  bottom. Each needs a few lines in its config, granting exactly that and
  nothing else; **✦ Settings › Set up native scrolling** (or `s` on that
  page) writes them for you, keeping a `.zero-backup` of the file -- or,
  over ssh, copies them to paste on your own machine. For kitty it's one
  line:

  ```
  remote_control_password "" scroll-window
  ```

  and for WezTerm a `user-var-changed` handler in `wezterm.lua`. zero asks
  the terminal once when it attaches; the settings page says what it
  found.
- **every other terminal**: zero lends the terminal the mouse, so the
  wheel is native, and takes it back the moment you're done: a click back
  into the window (focus report), a key, or 1.2 s after you stop (longer
  while you keep scrolling). Only a click during that moment goes to the
  terminal.
- or **Wheel = zero**, on any terminal: zero's own view, below.

**zero's own view** -- fullscreen mode always, inline with Settings →
Wheel = zero: the wheel (or Shift+PgUp) scrolls back right where you are,
drawn by zero, no copy mode:

- a slim scrollbar on the right and `↑ 18 lines up · type or click to
  return` say where you are
- output keeps coming while you read: the lines you're looking at stay
  put, `● new output ↓` says there's more, and the count grows
- everything above works in it: select (also shift+arrows from the
  keyboard, ↵ or `y` copies), links, middle click
- **typing, a click, esc, or the wheel to the bottom** takes you back live
- `/` (or ⌃B h, in either mode) searches as you type: every match in view
  lit, n / N for older and newer

## Inline or fullscreen

Pick in ✦ Settings → Mode (it switches live):

- **inline** (the default): zero lives under your prompt; output goes to
  your terminal's own scrollback, so its wheel, search and selection work.
- **fullscreen**: zero takes the window, like tmux, the bar on the last
  row. Leaving gives the terminal back exactly as it was. Scrolling back
  works as above (the terminal has no scrollback of its own in this mode),
  and programs can't wipe your terminal's scrollback.

## Split panes

`⌃B |` splits the tab side by side, `⌃B -` top and bottom (or find "split"
with `/`). Each pane is a shell of its own. Click a pane to type in it
(or `⌃B ←→↑↓`), drag in a pane to select its text, double click a
word, triple a line (it stops at the border; shift+drag in a pane whose
program uses the mouse), `⌃B z` to zoom a pane, drag a border
to resize (`⌃B ⇧←→` from the keyboard,
double-click a border to even it out), `⌃B x` closes a pane. The menu's preview of a split tab
shows all its panes. The bar shows a split tab as `zero ⊞3`. The wheel
scrolls the pane under it -- its program if it uses the mouse, else its
history. Panes need the whole window, so a split tab is shown fullscreen
(and goes back to inline when it's one pane again). They're saved like
everything else: after a reboot the tab comes back split, every pane a
fresh shell in its folder.

## What it fixes about tmux and zellij

- **Scrollback that works.** tmux and zellij replace it with their own
  copy mode. zero keeps your terminal's native scrollback, and the wheel
  scrolls back in place, no mode: output keeps coming, the lines you read
  stay put, and typing or a click brings you back.
- **Mouse that works.** Click, hover, drag tabs, select and copy (OSC 52),
  links, middle-click paste, wheel. No `set -g mouse on`, and a selection
  in a pane never runs into the next one.
- **No keys to memorise.** Everything is on the bar and in the menu;
  ⌃B alone shows the keys as clickable chips; `/` finds anything.
- **zero inside zero.** ssh into a box that runs zero and the prefix goes
  to the inner one (its tab shows ⇄); press it twice for the outer.
  No double-prefix dance, no remapping.
- **It comes back.** Detach, close the terminal, reboot, crash, lose the
  network: your windows and tabs come back, in their folders, with their
  output.
- **No config file to write.** Every setting is in the UI and applies
  live; the file is there if you want it.
- **Your terminal stays yours.** Your $TERM, true colour, kitty keyboard
  protocol, images and hyperlinks reach it untouched.

## How it works

zero is a server that owns your shells, and a thin client that shows one
window in your terminal. The difference from tmux is what the client does
with the output:

- **Live output goes to your terminal byte-for-byte.** Lines scroll into
  your terminal's own scrollback (the program's region is anchored at the
  top row, which every terminal still saves to history). Mouse-wheel,
  Shift+PgUp, search, select, copy, clickable links, kitty images, OSC 52
  clipboard and OSC 133 prompt jumps all work the way they do in a bare
  terminal.
- **The server still emulates every tab** (on [toe](https://github.com/1ay1/toe)),
  so when you open a window or switch tabs it can rebuild the tab in your
  terminal: history streamed as ordinary lines into native scrollback, soft
  wraps kept so your terminal can reflow them, then the screen, cursor and
  modes.
- **Queries are answered once.** Escape sequences that ask the terminal
  something (DA, cursor position, colour queries, XTVERSION, …) are taken
  out of the stream and answered by the server's emulator.
- **Background events** arrive as desktop notifications (OSC 9/99/777): a
  bell, or *"`cargo build` finished in work · api after 2m14s"*.

## Keys

You never need them (everything is on the bar), but the prefix is
**Ctrl+B**: press it alone and the bar shows the keys as clickable chips.
Change it with `--prefix a` or `ZERO_PREFIX=a`.

| keys       | does                                          |
|------------|-----------------------------------------------|
| `^b c`     | new tab                                       |
| `^b n/p`   | next / previous tab                           |
| `^b 1-9`   | go to that tab                                |
| `^b l`     | last tab                                      |
| `^b ,`     | rename this tab                               |
| `^b \|` `-`| split side by side / top and bottom           |
| `^b ←→↑↓`  | the pane that way                             |
| `^b z`     | zoom a pane (again: back)                     |
| `^b ⇧←→↑↓` | resize the pane (keep pressing ⇧ arrows)       |
| `^b x`     | close this tab                                |
| `^b s`     | every window and tab                          |
| `^b /`     | find anything                                 |
| `^b h`     | search this tab's history                     |
| `^b d`     | detach (the window keeps running)             |
| `^b o`     | settings                                      |
| `^b ?`     | help                                          |
| `^b ^b`    | send Ctrl+B to the program                    |

## Commands

```
zero [open] [name]            open a window here (-x: don't create)
zero new [name] [-d] [-- cmd] a new window (-d: keep it in the background)
zero ls                       windows and their tabs
zero close <name>             close a window and all its tabs
zero rename <from> <to>       rename a window
zero ssh [user@]host [name]   remote window, auto-installs zero over the same ssh connection
zero restart-server           restart the server as this zero: windows and running programs stay
zero kill-server              close every window and stop the server
```

**Upgrading keeps your windows.** When a new `zero` meets a server of
another version, the server hands everything over to the new binary: the
same process execs it, keeping your shells (they're its children), their
terminals and the socket, and every attached terminal reconnects. Your
programs never notice -- a running build, an editor, a ssh session go on.
The hand-off format is frozen ([`server/handoff.hpp`](include/zero/server/handoff.hpp)),
so any version can hand over to any later one.

## Design

All of zero is written in C++26 and leans on the type system to keep it
correct:

- **The wire protocol is derived from the message types by static
  reflection** ([`proto/wire.hpp`](include/zero/proto/wire.hpp)). There is no
  schema and no hand-written serialiser. A `consteval` fingerprint covers
  every struct, field and variant order, so two different builds refuse
  each other at the handshake and can never misread each other's data.
  A message that grows an unencodable field (a pointer, a map) doesn't compile.
- **The CLI is derived from structs** ([`commands.hpp`](include/zero/commands.hpp)).
  Each subcommand is a struct and each field is an option. `[[=doc("…")]]`
  annotations produce `zero help`.
- **Key bindings are an annotated enum**
  ([`client/keys.hpp`](include/zero/client/keys.hpp)). Dispatch and the help
  screen are generated from it, and lookups are checked with `static_assert`.
- **Both server and client are pure [jaal](https://github.com/agentty-org/jaal)
  programs.** `update(Model&, Msg) → Cmd` never touches a file descriptor.
  Effects (`to_client`, `to_pty`, `spawn`, `write_tty`, …) are typed data
  that a host interprets. A program that returns an effect its host can't
  perform fails to compile.
- **Strong ids** (`TabId` ≠ `WindowId` ≠ `ClientId`), an owning `Fd`,
  `std::expected` everywhere, and overlay state as a closed sum type.
- **The UI is [maya](https://github.com/1ay1/maya)**, in any of its
  themes (Catppuccin Mocha by default), kept in a single translation unit
  so it never slows down rebuilds of anything else.

Performance (debug build, this machine): keystroke echo round trip through
client → server → pty → server → client is **~60 µs p50**. The passthrough
filter runs at ~145 MB/s, and a full resync of 5000 history rows takes
**20 ms**. When a slow client falls behind, the server stops reading that
tab's pty, the same backpressure a real terminal applies, so memory never
balloons.

## Build

```sh
git submodule update --init --recursive
cmake --preset release && cmake --build --preset release
ctest --preset release          # unit tests + an end-to-end run in an isolated pty
```

You need GCC 16 or newer (for `-freflection`). Add `-DZERO_STATIC=ON` for a
static binary that `zero ssh` can copy to any Linux host of the same arch.

## Tests

`tests/e2e.cpp` runs the real binary on a pty, with a toe terminal model
playing the part of *your* terminal. That lets it check what a user would
actually get: that 300 lines of output end up in the outer terminal's own
scrollback, that re-attach replays them, that switching tabs never wipes
it, that what was on screen before zero stays (on screen, then in the
scrollback, never an ED 3), and that the tab bar and panel and full-screen programs leave it untouched.
It drives the mouse as raw SGR reports too: clicks, drags with lost
releases, word / line / block selection, links, scrolling back and
coming back, selection inside panes. It opens links through a fake opener,
so it never starts a browser. Each section has a 45 s limit: a hang names
its section and stops that run's processes instead of waiting forever
(`ZERO_E2E_TIMES=1` prints how long each took).
`tests/snapshot_test.cpp` checks resync fidelity the same way: render
terminal A, fold the result into a fresh terminal B, and compare them cell
for cell.
