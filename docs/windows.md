---
title: Windows
seo_title: zero on Windows: native terminal tabs, no WSL needed
description: "zero runs natively on Windows 10 (1809) and later with ConPTY: tabs for PowerShell, cmd, Git Bash and WSL that keep running when you close Windows Terminal."
section: Start
order: 12
---

# zero on Windows

zero runs natively on Windows 10 (1809) and later: one `zero.exe`, no WSL, no Cygwin, no MSYS2 runtime. It is the same zero as on Linux and macOS: shells keep running when you close the terminal; after a crash or reboot, zero windows and frame layouts return with fresh shells. Your terminal's scrollback, selection and search stay native too.

- **Each shell has a ConPTY**, the pseudo-console Windows Terminal and VS Code use. PowerShell, cmd, Git Bash, WSL, Nushell, vim, htop-likes: anything that runs in a console can run in a shell.
- **The server is a background process** of its own, with no console window. Close Windows Terminal (or VS Code, whose terminals end everything started in them) and your shells keep running; bare `zero` in any terminal opens the most recently used window, creating one if none exists.
- **Client and server talk over an AF_UNIX socket** in your profile, which Windows has had since 1803.
- **The terminal you run zero in** is used as it is: Windows Terminal, the classic console, WezTerm, Alacritty, mintty. Keys arrive as the terminal sends them, including Windows Terminal's full keyboard encoding (`Ctrl+B` is a key, not an escape sequence).

There aren't many terminal multiplexers that run on Windows itself. tmux and screen need a POSIX layer (WSL, Cygwin, MSYS2), and inside one they manage that layer's shells, not PowerShell's. zellij doesn't build for Windows. zero runs where your shells are.

## Install

None of these needs admin: zero installs for you alone, in your profile.

**The installer.** Download `zero-windows-x86_64-setup.exe` from the [latest release](https://github.com/1ay1/zero/releases/latest) and run it -- no UAC prompt. It puts `zero.exe` in `%LOCALAPPDATA%\Programs\zero`, on your `PATH`, in the Start menu and as a **zero** profile in Windows Terminal, and lists it in *Apps & features*, where it uninstalls cleanly. Running it again upgrades, even while zero runs: your windows keep going and move to the new version the next time you run `zero`. `/VERYSILENT` installs without a window.

**Scoop**, if you use it:

```powershell
scoop bucket add zero https://github.com/1ay1/zero
scoop install zero/zero
```

**One line in PowerShell:**

```powershell
irm https://raw.githubusercontent.com/1ay1/zero/main/install.ps1 | iex
```

That puts `zero.exe` in the same folder as the installer does (so either upgrades the other), adds it to your user `PATH` and the Windows Terminal profile. Open a new terminal and run `zero`. To pick a release or a folder:

```powershell
$env:ZERO_VERSION = "v0.5.0"; $env:ZERO_BIN = "C:\tools"; irm https://raw.githubusercontent.com/1ay1/zero/main/install.ps1 | iex
```

Or download `zero-windows-x86_64.zip` and put `zero.exe` anywhere on your `PATH`. On ARM64 Windows the x86_64 build runs under emulation.

## Shells for new tabs

A new tab starts your configured shell: `%SHELL%` if it names a program that exists, else PowerShell 7 (`pwsh`), else Windows PowerShell, else `cmd`. The ⚙ settings list every shell zero finds -- `pwsh`, `powershell`, `cmd`, Git Bash, Nushell, `wsl` -- and one click makes it the default. A command after the window name runs in the new tab instead:

```powershell
zero new build cargo watch -x test
zero new logs wsl -- journalctl -f
```

## Where things are

| | Windows | Linux, macOS |
|---|---|---|
| Settings | `%APPDATA%\zero\zero.vibe` | `~/.config/zero/zero.vibe` |
| Saved windows, hosts | `%LOCALAPPDATA%\zero\` | `~/.local/state/zero/` |
| Socket, server log | `%LOCALAPPDATA%\Temp\zero\default.sock(.log)` | `$XDG_RUNTIME_DIR/zero/` or `/tmp/zero-$UID/` |

`ZERO_SOCKET` and `ZERO_STATE` work the same everywhere.

## What's the same, what's different

Everything in the [guide](windows-and-tabs.md) works: tabs and windows, the bar and the menu, frames, find, the mouse, the inline and fullscreen modes, saved windows after a crash or a reboot.

Four things work differently, because Windows is different:

- **`zero restart-server` keeps your windows but not the programs in them.** On Linux and macOS the server becomes the new binary in place (`exec`), and its shells never notice. Windows has no `exec`: the new server restores each window's tabs and frame layouts, then starts each saved shell fresh in its folder, under its saved output -- exactly as after a reboot.
- **Keys go to a tab through the server.** On Linux and macOS a one-frame tab gets its shell's terminal handed straight to your client, one hop less per key. Windows can't pass a handle over a socket, so keys take the server's way; it adds a few microseconds.
- **A tab's title** follows the shell in its focused frame and shows the newest program started in that shell. ConPTY has no foreground process group. The shell's folder comes from what it reports (OSC 7 / OSC 9;9), or from the process itself.
- **Copying** puts the text on the Windows clipboard as well (OSC 52 reaches the terminal too). Links open with your default browser.

## Terminals

Use Windows Terminal if you can: it is fast, speaks every sequence zero uses, and sends keys exactly. The classic console (conhost) works too -- zero turns on its VT modes and turns off quick-edit, which would freeze output on a stray click. mintty (Git Bash, MSYS2) works as it does with any program.

## Building from source

zero needs GCC 16 or later for C++26 reflection; MSYS2's UCRT64 environment has it.

```sh
pacman -S --needed git mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja
git clone --recursive https://github.com/1ay1/zero && cd zero
cmake --preset release
cmake --build --preset release
ctest --preset release      # unit tests, and zero.exe end to end in a pseudo-console
```

`-DZERO_STATIC=ON` links a `zero.exe` that needs nothing but Windows' own DLLs (what the releases ship). How the Windows support is built -- ConPTY, AF_UNIX sockets and the console in maya and jaal, under the same API as forkpty and termios -- is in [architecture](architecture.md).
