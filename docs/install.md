---
title: Install
seo_title: Install zero: one-line installer for Linux, macOS and Windows
description: Install zero with one line on Linux, macOS or Windows, or with Homebrew, Debian, Fedora, Alpine, Arch, Nix or Scoop. Update it, build from source, or remove it.
section: Start
order: 10
---

# Install

```sh
curl -fsSL https://raw.githubusercontent.com/1ay1/zero/main/install.sh | sh
```

That puts one binary in `~/.local/bin/zero`. No root, nothing else to install. Prebuilt binaries exist for Linux (x86_64, aarch64), macOS 15 or later (Apple Silicon, Intel) and Windows 10 1809 or later (x86_64).

**Windows**, in PowerShell (no admin):

```powershell
irm https://raw.githubusercontent.com/1ay1/zero/main/install.ps1 | iex
```

That puts `zero.exe` in `%LOCALAPPDATA%\Programs\zero` and adds it to your `PATH`; `$env:ZERO_VERSION` and `$env:ZERO_BIN` work as below. Or run `zero-windows-x86_64-setup.exe` from the [latest release](https://github.com/1ay1/zero/releases/latest) (per user, no UAC prompt; uninstalls from Apps & features), or `scoop bucket add zero https://github.com/1ay1/zero; scoop install zero/zero`. See [zero on Windows](windows.md).

Two environment variables change what the script does:

```sh
ZERO_VERSION=v0.2.0 sh install.sh    # a specific release (default: latest)
ZERO_BIN=/usr/local/bin sh install.sh # another directory (default: ~/.local/bin)
```

Make sure the directory is on your `PATH`.

On another machine, install it the same way, then `ssh` there and run `zero`. See [ssh](ssh.md).

## With your package manager

**macOS (or Linux) with Homebrew**: this repository is its own tap.

```sh
brew tap 1ay1/zero https://github.com/1ay1/zero
brew install 1ay1/zero/zero
```

`brew upgrade` keeps it current. The macOS binary needs nothing but macOS itself (no GCC runtime, no Homebrew libraries); CI installs it on a clean Mac of each kind before every release.

On Linux, every release also has native packages for x86_64 and aarch64 on its [release page](https://github.com/1ay1/zero/releases/latest). They hold the same static binary, so pick the one your system uses. Each is installed and run on that distro in CI before it's published.

**Debian, Ubuntu, Mint, Pop!\_OS**: download the `.deb`, then

```sh
sudo apt install ./zero-term_*_amd64.deb
```

**Fedora, RHEL, Rocky, Alma**: download the `.rpm`, then

```sh
sudo dnf install ./zero-term-*.x86_64.rpm
```

**openSUSE**: `sudo zypper install --allow-unsigned-rpm ./zero-term-*.x86_64.rpm`

**Alpine**: `sudo apk add --allow-untrusted ./zero-term_*_x86_64.apk`

**Arch Linux**: from the AUR, which also keeps it updated:

```sh
yay -S zero-term-bin      # or paru, or any AUR helper
```

**NixOS, or Nix anywhere**:

```sh
nix run github:1ay1/zero               # try it
nix profile install github:1ay1/zero   # install it
```

On aarch64, take the `arm64` / `aarch64` file instead. The packages are named `zero-term`, because `zero` is taken by an unrelated program in some repositories; the command is still `zero`.

## Check it works

```sh
zero version
```

## Update

Run the same line again (or update with your package manager). Your windows keep running through the update: the running server swaps itself for the new version, keeping your shells and the programs in them, and your terminals reconnect to the window and tab they showed. See [what survives what](survives.md#upgrading).

> **Note** A server older than 0.4 can't hand over, and says so. Then `zero kill-server` (it closes your windows) and start again.

## Build from source

You need GCC 16 or newer. zero is C++26 and uses reflection (`-freflection`).

On Linux:

```sh
git clone https://github.com/1ay1/zero
cd zero
git submodule update --init --recursive
cmake --preset release && cmake --build --preset release
```

The release binaries are static: they run on any Linux of the same architecture. A binary you build yourself is static only with `-DZERO_STATIC=ON`.

### macOS

With Homebrew's GCC (CI builds this and runs it on every push):

```sh
brew install gcc ninja
git clone --recursive https://github.com/1ay1/zero && cd zero
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=g++-16 -DCMAKE_C_COMPILER=gcc-16
cmake --build build --target zero
cp build/zero ~/.local/bin/   # or anywhere on your PATH
```

## Uninstall

```sh
zero kill-server                 # closes every window
rm ~/.local/bin/zero
rm -r ~/.config/zero ~/.local/state/zero
```

`~/.config/zero` holds your settings; `~/.local/state/zero` holds saved windows.

On Windows: *Apps & features* → zero → Uninstall (if you used the installer; it stops the server and takes zero off your `PATH`), or:

```powershell
zero kill-server
Remove-Item -Recurse "$env:LOCALAPPDATA\Programs\zero", "$env:APPDATA\zero", "$env:LOCALAPPDATA\zero"
```
