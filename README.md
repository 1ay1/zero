# ⚡ zero

**Sessions that survive. Scrollback that's yours.**

tmux and screen give you persistent sessions but take your terminal away:
they repaint everything into a box, so scrolling, search, selection,
hyperlinks, images and reflow all go through *their* emulation and stop
being native. zero keeps sessions alive without doing any of that.

```
$ zero            # attach (the most recent session, or a new one)
$ zero work       # attach to "work", creating it if needed
$ zero ssh box    # the same thing on another machine (installs zero there if needed)
```

## How it works

zero is a server that owns your shells, and a thin client that attaches your
terminal to one of them. The difference from tmux is what the client does
with the output:

- **Live output goes to your terminal byte-for-byte.** Lines scroll into
  your terminal's own scrollback. Mouse-wheel, Shift+PgUp, search, select,
  copy, clickable links, kitty images, OSC 52 clipboard and OSC 133 prompt
  jumps all work the way they do in a bare terminal, because it *is* a bare
  terminal.
- **The server still emulates every session** (on [toe](https://github.com/1ay1/toe)),
  so when you attach or switch it can rebuild the session in your terminal:
  history streamed as ordinary lines into native scrollback, soft wraps kept
  so your terminal can reflow them, then the screen, cursor and modes.
- **Queries are answered once.** Escape sequences that ask the terminal
  something (DA, cursor position, colour queries, XTVERSION, …) are taken
  out of the stream and answered by the server's emulator. Ten attached
  terminals don't put ten replies into your program's input.
- **No status bar and no borders.** The window title says where you are
  (`[work] vim`). Background events arrive as desktop notifications (OSC
  9/99/777): a bell, or *"`cargo build` finished in api after 2m14s"*.

## Keys

The prefix is **Ctrl+B**. Change it with `--prefix a` or `ZERO_PREFIX=a`.
It still works when a program has turned on the kitty keyboard protocol.

| keys     | does                                               |
|----------|----------------------------------------------------|
| `^b s`   | session switcher: fuzzy find, live preview, create |
| `^b d`   | detach                                             |
| `^b c`   | new session in the current directory               |
| `^b n/p` | next / previous session                            |
| `^b l`   | last session                                       |
| `^b ,`   | rename                                             |
| `^b x`   | kill                                               |
| `^b ?`   | help                                               |
| `^b ^b`  | send Ctrl+B to the program                         |

Overlays (switcher, help, prompts) are drawn on the alternate screen, so when
they close your primary screen and its scrollback are exactly as they were.
In the switcher, type to filter. Enter switches, or creates a session with the
name you typed. `^x` kills, `^r` renames.

## Commands

```
zero [attach] [name]         attach (-x: don't create)
zero new [name] [-d] [-- cmd] new session (-d: leave it detached)
zero ls                       list sessions
zero kill <name>              end a session
zero rename <from> <to>
zero ssh [user@]host [name]   remote attach, auto-installs zero over the same ssh connection
zero kill-server
```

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
- **Strong ids** (`SessionId` ≠ `ClientId`), an owning `Fd`,
  `std::expected` everywhere, and overlay state as a closed sum type.
- **The UI is [maya](https://github.com/1ay1/maya)**, in Catppuccin Mocha,
  kept in a single translation unit so it never slows down rebuilds of
  anything else.

Performance (debug build, this machine): keystroke echo round trip through
client → server → pty → server → client is **~60 µs p50**. The passthrough
filter runs at ~145 MB/s, and a full resync of 5000 history rows takes
**20 ms**. When a slow client falls behind, the server stops reading that
session's pty, the same backpressure a real terminal applies, so memory never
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
scrollback, that re-attach replays them, that switching sessions swaps
scrollback, and that overlays and full-screen programs leave it untouched.
`tests/snapshot_test.cpp` checks resync fidelity the same way: render
terminal A, fold the result into a fresh terminal B, and compare them cell
for cell.
