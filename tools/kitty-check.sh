#!/bin/sh
# zero in a real kitty, on a virtual display (Xvfb): nothing near your own screen.
#   tools/kitty-check.sh [path/to/zero]
# Checks, by looking at the pixels kitty drew:
#   - a picture in a split tab's frame shows, at its own size, in that frame
#   - a panel over the frame takes it away, closing the panel brings it back
#   - a tab name with a family emoji is as wide as two letters (clusters measured)
# Needs: Xvfb, kitty, ImageMagick (import), python3 with PIL.
set -u
ZERO=${1:-./build/release/zero}
case $ZERO in /*) ;; *) ZERO=$PWD/$ZERO ;; esac
[ -x "$ZERO" ] || { echo "no zero at $ZERO"; exit 2; }
for t in Xvfb kitty import python3; do command -v $t >/dev/null || { echo "needs $t"; exit 2; }; done
python3 -c "import PIL" 2>/dev/null || { echo "needs python3 PIL"; exit 2; }

D=:${ZERO_CHECK_DISPLAY:-77}
W=$(mktemp -d /tmp/zero-kitty.XXXXXX)
mkdir -p "$W/home" "$W/run"; chmod 700 "$W/run"
KS=$W/kitty.sock
K="kitty @ --to unix:$KS"
fails=0
ok() { echo "ok   $1"; }
bad() { echo "FAIL $1"; fails=$((fails + 1)); }

cleanup() {
    timeout 10 $K close-tab --match all >/dev/null 2>&1
    ZERO_SOCKET=$W/zero.sock timeout 10 "$ZERO" kill-server >/dev/null 2>&1
    [ -n "${XPID:-}" ] && kill "$XPID" 2>/dev/null
    rm -rf "$W"
}
trap cleanup EXIT

setsid Xvfb $D -screen 0 1280x800x24 </dev/null >"$W/x.log" 2>&1 &
XPID=$!
i=0; until [ -S /tmp/.X11-unix/X${D#:} ] || [ $i -gt 50 ]; do i=$((i + 1)); sleep 0.1; done
[ -S /tmp/.X11-unix/X${D#:} ] || { echo "Xvfb didn't start"; exit 2; }

# a 200 x 100 picture: red left half, blue right
python3 - "$W/rb.png" <<'EOF'
import sys
from PIL import Image
im = Image.new('RGB', (200, 100))
for x in range(200):
    for y in range(100):
        im.putpixel((x, y), (255, 0, 0) if x < 100 else (0, 0, 255))
im.save(sys.argv[1])
EOF
cat >"$W/count.py" <<'EOF'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert('RGB'); px = im.load(); W, H = im.size
xs = []; ys = []
for y in range(0, H, 2):
    for x in range(0, W, 2):
        r, g, b = px[x, y]
        if (r > 200 and g < 40 and b < 40) or (b > 200 and r < 40 and g < 40):
            xs.append(x); ys.append(y)
print(len(xs), min(xs) if xs else -1, min(ys) if ys else -1, max(xs) if xs else -1, max(ys) if ys else -1)
EOF
cat >"$W/extent.py" <<'EOF'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert('RGB'); px = im.load()
bg = px[700, 30]
xs = [x for x in range(0, 700) for y in range(22, 38, 2) if px[x, y] != bg]
print(max(xs) if xs else -1)
EOF

launch() {  # the zero server and kitty, fresh
    timeout 10 $K close-tab --match all >/dev/null 2>&1
    ZERO_SOCKET=$W/zero.sock timeout 10 "$ZERO" kill-server >/dev/null 2>&1
    rm -f "$KS"
    env -i PATH="$PATH" HOME="$W/home" XDG_RUNTIME_DIR="$W/run" DISPLAY=$D LIBGL_ALWAYS_SOFTWARE=1 ZERO_SOCKET="$W/zero.sock" SHELL=/bin/bash \
        setsid kitty --config NONE -o linux_display_server=x11 -o allow_remote_control=yes --listen-on "unix:$KS" \
        -o initial_window_width=120c -o initial_window_height=36c -o font_size=11 -o remember_window_size=no -o confirm_os_window_close=0 \
        sh -c "'$ZERO' open real; sleep 900" </dev/null >"$W/k.log" 2>&1 &
    i=0; until [ -S "$KS" ] || [ $i -gt 80 ]; do i=$((i + 1)); sleep 0.1; done
    waitfor "zero"
    printf '\033' | timeout 10 $K send-text --stdin  # (the welcome page)
}
waitfor() {  # the kitty window's text has $1, within ~8 s
    i=0; until timeout 5 $K get-text 2>/dev/null | grep -q "$1"; do i=$((i + 1)); [ $i -gt 40 ] && return 1; sleep 0.2; done
}
shot() { DISPLAY=$D timeout 20 import -window root "$1"; }
pictures() {  # shots until the count of picture pixels is $2 (zero or not), within ~10 s; the last count in $PIC
    i=0
    while [ $i -le 30 ]; do
        shot "$W/s.png"
        PIC=$(python3 "$W/count.py" "$W/s.png")
        n=${PIC%% *}
        if [ "$2" = yes ] && [ "$n" -gt 1000 ]; then return 0; fi
        if [ "$2" = no ] && [ "$n" -eq 0 ]; then return 0; fi
        i=$((i + 1)); sleep 0.3
    done
    return 1
}

# 1. a picture in the right frame
launch
printf '\002|' | timeout 10 $K send-text --stdin
waitfor "│"
printf 'kitty +kitten icat --align left %s; echo PLACED\r' "$W/rb.png" | timeout 10 $K send-text --stdin
if pictures x yes; then
    set -- $PIC
    # 120 columns: the right frame starts at column 60; the picture is 200 x 100 px, drawn as is
    if [ "$2" -ge 400 ] && [ $(($4 - $2)) -ge 190 ] && [ $(($4 - $2)) -le 205 ] && [ $(($5 - $3)) -ge 90 ] && [ $(($5 - $3)) -le 105 ]; then ok "a picture shows in its frame, at its size ($PIC)"; else bad "the picture is somewhere else ($PIC)"; fi
else
    bad "no picture drawn"
fi
# 2. a panel over it
printf '\002s' | timeout 10 $K send-text --stdin
waitfor "windows"
if pictures x no; then ok "a panel takes the picture away"; else bad "the picture stayed under the panel ($PIC)"; fi
printf '\033' | timeout 10 $K send-text --stdin
if pictures x yes; then ok "closing the panel brings it back"; else bad "the picture didn't come back"; fi

# 3. clusters: "a<family>b" is as wide as "aXXb"
extent() {  # the bar's width, with the window named $1
    launch
    ZERO_SOCKET=$W/zero.sock timeout 10 "$ZERO" rename real "$1" >/dev/null
    i=0; until ! timeout 5 $K get-text | grep -q "⚡ real"; do i=$((i + 1)); [ $i -gt 30 ] && break; sleep 0.2; done
    i=0; while [ $i -lt 30 ]; do shot "$W/b.png"; E=$(python3 "$W/extent.py" "$W/b.png"); [ "$E" -gt 0 ] && break; i=$((i + 1)); sleep 0.3; done
    echo "$E"
}
A=$(extent "aXXb")
B=$(extent "a👨‍👩‍👧b")
if [ "$A" -gt 0 ] && [ "$A" = "$B" ]; then ok "a family emoji in a name takes two cells ($A px)"; else bad "the family emoji's name is $B px wide, two letters $A"; fi

[ $fails -eq 0 ] && echo "kitty check passed" || echo "$fails failed"
exit $((fails > 0))
