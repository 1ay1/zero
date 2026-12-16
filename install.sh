#!/bin/sh
# zero: install the latest release into ~/.local/bin (no root, no compiler).
# Linux (x86_64, aarch64) and macOS (Apple Silicon, Intel). Windows: install.ps1.
#
#   curl -fsSL https://raw.githubusercontent.com/1ay1/zero/main/install.sh | sh
#
# ZERO_VERSION=v0.2.0 picks a release; ZERO_BIN=/usr/local/bin puts it elsewhere.
set -eu

# (all of it in one function, run on the last line: a download cut short
# partway never runs half a script)
main() {

repo=1ay1/zero
bin=${ZERO_BIN:-$HOME/.local/bin}
version=${ZERO_VERSION:-latest}

case "$(uname -s)" in
    Linux) os=linux ;;
    Darwin) os=macos ;;
    MINGW* | MSYS* | CYGWIN*)
        echo "zero: on Windows, in PowerShell: irm https://raw.githubusercontent.com/$repo/main/install.ps1 | iex" >&2; exit 1 ;;
    *) echo "zero: no prebuilt binary for $(uname -s); build from source: https://github.com/$repo" >&2; exit 1 ;;
esac
case "$(uname -m)" in
    x86_64 | amd64) arch=x86_64 ;;
    aarch64 | arm64) arch=aarch64 ;;
    *) echo "zero: no prebuilt binary for $(uname -m); build from source: https://github.com/$repo" >&2; exit 1 ;;
esac
# Rosetta reports x86_64 to a translated shell; an Apple Silicon Mac gets
# the native binary anyway.
if [ "$os" = macos ] && [ "$(sysctl -n hw.optional.arm64 2>/dev/null)" = 1 ]; then
    arch=aarch64
fi

asset=zero-$os-$arch
if [ "$version" = latest ]; then
    url=https://github.com/$repo/releases/latest/download/$asset
else
    url=https://github.com/$repo/releases/download/$version/$asset
fi

fetch() {
    if command -v curl >/dev/null 2>&1; then curl --proto '=https' --tlsv1.2 -fsSL "$1" -o "$2"
    elif command -v wget >/dev/null 2>&1; then wget -qO "$2" "$1"
    else echo "zero: need curl or wget" >&2; exit 1; fi
}

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"; rm -f "$bin/.zero.$$"' EXIT
echo "zero: downloading $asset ($version)"
fetch "$url" "$tmp/zero"
fetch "$url.sha256" "$tmp/zero.sha256"
want=$(cut -d' ' -f1 "$tmp/zero.sha256")
have=$( (sha256sum "$tmp/zero" 2>/dev/null || shasum -a 256 "$tmp/zero") | cut -d' ' -f1)
if [ "$want" != "$have" ]; then
    echo "zero: checksum mismatch -- not installing" >&2
    exit 1
fi
chmod +x "$tmp/zero"
# curl doesn't set com.apple.quarantine, but a browser download moved here
# would; either way the binary is ad-hoc signed, which is all arm64 needs.
[ "$os" = macos ] && xattr -d com.apple.quarantine "$tmp/zero" 2>/dev/null || true
mkdir -p "$bin"
# next to where it goes, then renamed over it: one atomic step on one
# filesystem, and fine while a zero is running (a copy over it is "text file busy")
cp "$tmp/zero" "$bin/.zero.$$"
mv -f "$bin/.zero.$$" "$bin/zero"
echo "zero: installed $("$bin/zero" version) → $bin/zero"
case ":$PATH:" in
    *":$bin:"*) echo "zero: run \`zero\` to start" ;;
    *) echo "zero: add $bin to your PATH, then run \`zero\`" ;;
esac
}

main "$@"
