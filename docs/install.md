---
title: Install
description: Install zero with one line, update it, build it from source, or remove it.
section: Start
order: 10
---

# Install

```sh
curl -fsSL https://raw.githubusercontent.com/1ay1/zero/main/install.sh | sh
```

That puts one static binary in `~/.local/bin/zero`. No root, nothing else to install. Prebuilt binaries exist for Linux on x86_64 and aarch64.

Two environment variables change what the script does:

```sh
ZERO_VERSION=v0.2.0 sh install.sh    # a specific release (default: latest)
ZERO_BIN=/usr/local/bin sh install.sh # another directory (default: ~/.local/bin)
```

Make sure the directory is on your `PATH`.

Other machines don't need this: `zero ssh host` copies zero over for you. See [ssh](ssh.md).

## Check it works

```sh
zero version
```

## Update

Run the same line again. Your windows keep running: when the new zero meets a server of another version, the server hands everything over to the new binary in the same process, with your shells and the programs in them. Your terminals reconnect to the window and tab they showed. See [what survives what](survives.md#upgrading).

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

Add `-DZERO_STATIC=ON` for a static binary that `zero ssh` can copy to any Linux host of the same architecture.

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
