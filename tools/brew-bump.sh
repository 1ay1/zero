#!/bin/sh
# Point the Homebrew formula (HomebrewFormula/zero.rb) at a release: its
# version, and each binary's checksum from the release's own .sha256 files.
# Portable (macOS and Linux): CI runs it on a Mac to test the formula, and
# tools/aur-bump.sh runs it with the rest.
#
#   tools/brew-bump.sh v0.4.4
set -eu
cd "$(dirname "$0")/.."
tag=${1:?usage: tools/brew-bump.sh vX.Y.Z}
ver=${tag#v}
f=HomebrewFormula/zero.rb
perl -pi -e "s/^  version \".*\"/  version \"$ver\"/" "$f"
for a in macos-aarch64 macos-x86_64 linux-aarch64 linux-x86_64; do
    s=$(curl -fsSL "https://github.com/1ay1/zero/releases/download/$tag/zero-$a.sha256") ||
        { echo "brew-bump: no $a binary for $tag yet (CI still running?)" >&2; exit 1; }
    s=${s%% *}
    [ ${#s} -eq 64 ] || { echo "brew-bump: bad checksum for $a" >&2; exit 1; }
    # the sha256 line right after this binary's url
    perl -0pi -e "s|(/zero-$a\"\\n\\s+sha256 \")[0-9a-f]{64}|\${1}$s|" "$f"
done
echo "brew-bump: $f is zero $ver"
