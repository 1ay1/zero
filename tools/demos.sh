#!/bin/sh
# Record zero's demos: site/casts/<name>.script -> <name>.cast (maya grid
# frames, by build/release/tests/zero_cast), then the README's GIF and the
# site's still of each (site/demos/). Every recording runs the real zero in
# its own pty, HOME and server; nothing touches your terminal or your zero.
#
#   tools/demos.sh [name ...]          default: every script
#
# Needs a release build (cmake --build --preset release --target zero zero_cast)
# and python3 with Pillow.
set -eu
cd "$(dirname "$0")/.."
cast=build/release/tests/zero_cast
zero=build/release/zero
[ -x "$cast" ] && [ -x "$zero" ] || { echo "demos: build zero and zero_cast first" >&2; exit 1; }
names=${*:-$(ls site/casts/*.script | sed 's|.*/||; s|\.script$||')}
mkdir -p site/demos
for n in $names; do  # side by side: each has its own everything
    (
        timeout 120 "$cast" "$zero" "site/casts/$n.script" > "site/casts/$n.cast.tmp"
        mv "site/casts/$n.cast.tmp" "site/casts/$n.cast"
        title="zero · $n"; [ "$n" = zero ] && title="zero"
        timeout 300 python3 tools/cast_gif.py "site/casts/$n.cast" "site/demos/$n.gif" --title "$title" --poster "site/demos/$n.png"
    ) &
done
wait
