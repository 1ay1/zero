#!/bin/sh
# Point the packages that fetch a release at it: the AUR's zero-term-bin
# (version, checksums from the release's own .sha256 files and the tagged
# LICENSE, .SRCINFO), the Nix flake and the Homebrew formula. (.deb, .rpm, .apk and the Arch
# package are built by CI with the release itself: packaging/nfpm.yaml.)
#
#   tools/aur-bump.sh v0.4.2
#
# CI runs it after every release (.github/workflows/publish.yml), commits
# the result to main and pushes packaging/aur/zero-term-bin to the AUR.
set -eu
cd "$(dirname "$0")/.."
tag=${1:?usage: tools/aur-bump.sh vX.Y.Z}
ver=${tag#v}
dir=packaging/aur/zero-term-bin
sum() {  # (curl alone: in a pipeline its failure would be lost)
    s=$(curl -fsSL "https://github.com/1ay1/zero/releases/download/$tag/zero-linux-$1.sha256") || return 1
    s=${s%% *}
    [ ${#s} -eq 64 ] || return 1
    printf '%s' "$s"
}
x86=$(sum x86_64) || { echo "aur-bump: no x86_64 binary for $tag yet (CI still running?)" >&2; exit 1; }
arm=$(sum aarch64) || { echo "aur-bump: no aarch64 binary for $tag yet" >&2; exit 1; }
lic=$(git show "$tag:LICENSE" | sha256sum | cut -d' ' -f1)
sed -i -e "s/^pkgver=.*/pkgver=$ver/" -e "s/^pkgrel=.*/pkgrel=1/" \
       -e "s/^sha256sums=.*/sha256sums=('$lic')/" \
       -e "s/^sha256sums_x86_64=.*/sha256sums_x86_64=('$x86')/" \
       -e "s/^sha256sums_aarch64=.*/sha256sums_aarch64=('$arm')/" "$dir/PKGBUILD"
(cd "$dir" && makepkg --printsrcinfo > .SRCINFO)
echo "aur-bump: $dir is zero-term-bin $ver"
# the Nix flake: the same binaries
sed -i -e "s/^      version = \".*\";/      version = \"$ver\";/" \
       -e "s/\(x86_64-linux = { arch = \"x86_64\"; sha256 = \"\)[0-9a-f]*/\1$x86/" \
       -e "s/\(aarch64-linux = { arch = \"aarch64\"; sha256 = \"\)[0-9a-f]*/\1$arm/" flake.nix
echo "aur-bump: flake.nix is zero $ver"
# Homebrew: macOS and Linux binaries
sh tools/brew-bump.sh "$tag"
# Scoop (Windows, per user): the zip and its hash
win=$(curl -fsSL "https://github.com/1ay1/zero/releases/download/$tag/zero-windows-x86_64.zip.sha256") \
    || { echo "aur-bump: no Windows zip for $tag yet" >&2; exit 1; }
win=${win%% *}
[ ${#win} -eq 64 ] || { echo "aur-bump: bad Windows checksum for $tag" >&2; exit 1; }
sed -i -e "s/^    \"version\": \".*\",/    \"version\": \"$ver\",/" \
       -e "s|releases/download/v[0-9][^/]*/zero-windows-x86_64.zip\"|releases/download/$tag/zero-windows-x86_64.zip\"|" \
       -e "s/^            \"hash\": \"[0-9a-f]*\"/            \"hash\": \"$win\"/" bucket/zero.json
echo "aur-bump: bucket/zero.json is zero $ver"
