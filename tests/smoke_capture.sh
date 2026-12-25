#!/bin/sh
# Smoke test of --capture under Xvfb (software GL, no window manager, pixels
# copied through the CPU, which is the only path there): tests/capture_client.c
# opens a window of four coloured quadrants, and xrdome shows it while it is
# covered, moved, resized, hidden, closed, and replaced. Dumped frames are
# measured; 3D goes through tests/fake_depth_helper.py.
# usage: smoke_capture.sh XRDOME CAPTURE_CLIENT FAKE_HELPER
# Exits 77 (meson: skipped) when xvfb-run, timeout or python3 is missing.
set -u

xrdome=$1
client=$2
helper=$3
case $xrdome in /*) ;; *) xrdome=$(pwd)/$xrdome ;; esac
case $client in /*) ;; *) client=$(pwd)/$client ;; esac
case $helper in /*) ;; *) helper=$(pwd)/$helper ;; esac

for tool in xvfb-run timeout python3; do
    command -v "$tool" >/dev/null 2>&1 || { echo "skip: $tool not found"; exit 77; }
done

work=$(mktemp -d "${TMPDIR:-/tmp}/xrdome-capture.XXXXXX") || exit 1
work=$(cd "$work" && pwd)
trap 'rm -rf "$work"' EXIT
export LIBGL_ALWAYS_SOFTWARE=1
export XRDOME_XR_DRIVER_DIR="$work/no-xr-driver"
export XDG_STATE_HOME="$work/state"
export XDG_CACHE_HOME="$work/cache"
export XDG_CONFIG_HOME="$work/config" # no ini: the defaults
export FAKE_DEPTH_IDLE=2 FAKE_DEPTH_STEP=1
export work xrdome client

fail=0
check() { # check DESCRIPTION CONDITION-EXIT-STATUS
    if [ "$2" -eq 0 ]; then echo "ok:   $1"; else echo "FAIL: $1"; fail=1; fi
}

# One case on its own display: the clients, then xrdome, whose arguments may
# hold @ID@ for the first client's window. The clients' actions count from the
# moment a line of xrdome's stderr matches $GO, so a slow start does not
# matter; GO=now starts them with xrdome, and GO=first before it.
cat >"$work/case.sh" <<'EOS'
n=$1
shift
wait_for() { # wait_for PATTERN FILE: at most 20 s
    _i=0
    until grep -q "$1" "$2" 2>/dev/null; do
        _i=$((_i + 1))
        [ "$_i" -gt 400 ] && return 1
        sleep 0.05
    done
}
clients=
i=0
for spec in "$CLIENT1" "$CLIENT2"; do
    [ -n "$spec" ] || continue
    i=$((i + 1))
    "$client" --go "$work/$n.go" $spec >"$work/$n.client$i" 2>&1 &
    clients="$clients $!"
    wait_for '^window' "$work/$n.client$i"
done
id=$(sed -n 's/^window //p' "$work/$n.client1" | head -n 1)
if [ "$GO" = first ]; then
    : >"$work/$n.go"
    wait_for '^closed' "$work/$n.client1"
fi
for a; do # the arguments again, with the id put in
    shift
    [ "$a" = @ID@ ] && a=$id
    set -- "$@" "$a"
done
[ "$GO" = now ] && : >"$work/$n.go"
(
    timeout 60 "$xrdome" --windowed --pose null --zoom 0.8 --dither off "$@" >"$work/$n.err" 2>&1
    echo $? >"$work/$n.rc"
    date +%s.%N >"$work/$n.end"
) &
run=$!
case $GO in
first | now) ;;
*)
    until grep -q "$GO" "$work/$n.err" 2>/dev/null || [ -s "$work/$n.rc" ]; do sleep 0.05; done
    : >"$work/$n.go"
    ;;
esac
wait "$run"
kill $clients
wait
EOS

# run NAME CLIENT-ARGS XRDOME-ARGS...
GO='^video texture:' CLIENT2=
export GO CLIENT2
run() {
    _n=$1 CLIENT1=$2
    shift 2
    export CLIENT1
    XDG_RUNTIME_DIR="$work/$_n.run"
    export XDG_RUNTIME_DIR
    mkdir -p "$XDG_RUNTIME_DIR"
    _d=$first_display
    while [ -d "$work/display$_d" ]; do _d=$((_d + 1)); done
    mkdir "$work/display$_d"
    xvfb-run -n "$_d" -a -s "-screen 0 1920x1080x24" sh "$work/case.sh" "$_n" "$@" \
        >"$work/$_n.out" 2>&1
}
# shows NAME CLIENT-ARGS FRAMES ARGS...: capture the client's window, dump the last frame
shows() {
    _s=$1 _c=$2 _f=$3
    shift 3
    run "$_s" "--title Quad $_c" --capture-copy --frames "$_f" --dump-frame "$work/$_s.ppm" \
        --capture quad "$@"
}

esc=$(printf '\033')

# Three lanes side by side, each with its own range of display numbers. A number
# is used once: Arch's xvfb-run does not wait for its server to end, and the next
# server on the same number fails while the last one is still there. -n comes
# before -a, because there the later of the two decides.
lane1() {
    first_display=140
    shows plain "" 60
    shows still "--static" 60
    shows cover "cover@0" 150
    shows move "move=-320,80@0" 150
    shows border "--border 10" 60
    shows resize "resize=800x600@300" 220
    shows tiny "resize=1x1@300 resize=640x360@1300 flip@1600" 260
    (CLIENT2="--title game-two"
     run two "--title Game-One" --capture-copy --capture GAME)
    run none "--title Quad" --capture-copy --capture no-such-title
    (GO='^capture: click'
     run click "--title Quad click=1@100" --capture-copy --frames 60 \
         --dump-frame "$work/click.ppm" --capture pick
     run right "--title Quad click=3@100" --capture-copy --capture pick
     run escape "--title Quad escape@100" --capture-copy --capture pick)
}
lane2() {
    first_display=170
    shows hide "unmap@300" 200
    shows show "unmap@300 map@1000 flip@1500" 280
    run close "--title Quad close@300" --capture-copy --capture quad
    shows replace "replace@300 flip@1000" 300
    (CLIENT2="--title Newer --class Same close@300"
     run older "--title Older --class Same" --capture-copy --capture newer)
    run fallback "--title Quad" --frames 60 --dump-frame "$work/fallback.ppm" --capture quad
}
lane3() {
    first_display=200
    shows paint3d "" 420 --press d --depth-helper "$helper"
    shows stop3d "stop@1000" 420 --press d --depth-helper "$helper"
    run title "--title a$esc[31mb" --capture-copy --frames 30 --press i --capture @ID@
    (GO=first
     run gone "--title Quad close@0" --capture-copy --capture @ID@)
    (GO=now
     for ms in 0 60 120 250; do
         run "vanish$ms" "--title Quad close@$ms" --capture-copy --capture @ID@
     done)
}
lane1 &
l1=$!
lane2 &
l2=$!
lane3 &
l3=$!
wait $l1 $l2 $l3

rc() { cat "$work/$1.rc" 2>/dev/null || echo none; }
status() { # status NAME WANTED
    _r=$(rc "$1")
    check "$1: exit $2 (got $_r)" "$([ "$_r" = "$2" ]; echo $?)"
    [ "$_r" = "$2" ] || sed 's/^/      /' "$work/$1.err"
}
xrd_lines() { grep '^xrdome:' "$work/$1.err"; }
quiet() { [ -z "$(xrd_lines "$1")" ]; check "$1: no errors, warnings or notes" $?; }
same() { cmp -s "$work/$1.ppm" "$work/$2.ppm"; check "$1: $3" $?; }
window() { sed -n 's/^window //p' "$work/$1.client${3:-1}" | sed -n "$2p"; }

# quads PPM: "<width> <height> <colours> <whole> <eyes identical>" of the
# picture in the left eye: the box of lit pixels, the quadrants' colours by
# rows from the top left, whether each pixel has its quadrant's colour, and
# whether the right eye's half is the same.
quads() {
python3 -I - "$1" <<'PY'
import sys
data = open(sys.argv[1], "rb").read()
magic, size, maxval, px = data.split(b"\n", 3)
w, h = map(int, size.split())
assert magic == b"P6" and len(px) == w * h * 3, "bad PPM"
eye = w // 2
NAMES = {(255, 0, 0): "r", (0, 255, 0): "g", (0, 0, 255): "b", (255, 255, 255): "w", (0, 0, 0): "k"}
def at(x, y):
    i = (y * w + x) * 3
    return NAMES.get(tuple(px[i:i + 3]), "?")
rows = [y for y in range(h) if any(px[y * w * 3:(y * w + eye) * 3])]
if not rows:
    print("0 0 none no yes")
    sys.exit()
top, bottom = rows[0], rows[-1]
lit = [x for x in range(eye) if at(x, (top * 3 + bottom) // 4) != "k" or at(x, (top + bottom * 3) // 4) != "k"]
left, right = lit[0], lit[-1]
pw, ph = right - left + 1, bottom - top + 1
got = [at(left + pw * (1 + 2 * (i % 2)) // 4, top + ph * (1 + 2 * (i // 2)) // 4) for i in range(4)]
whole = True
for y in range(top + 2, bottom - 1):
    if abs(y - (top + bottom) / 2) < 3:
        continue
    for x in range(left + 2, right - 1):
        if abs(x - (left + right) / 2) >= 3:
            whole &= at(x, y) == got[(y > (top + bottom) / 2) * 2 + (x > (left + right) / 2)]
same = all(px[y * w * 3:(y * w + eye) * 3] == px[(y * w + eye) * 3:(y + 1) * w * 3] for y in range(h))
print(pw, ph, "".join(got), "yes" if whole else "no", "yes" if same else "no")
PY
}
# picture NAME COLOURS ASPECT DESCRIPTION
picture() {
    _q=$(quads "$work/$1.ppm")
    echo "$_q" | awk -v c="$2" -v a="$3" '{ d = $2 ? $1 / $2 / a - 1 : 1; exit !($3 == c && $4 == "yes" && d < 0.02 && d > -0.02) }'
    check "$1: $4 ($_q)" $?
}

# 1. The window, the right way up; one that painted once, before xrdome started.
status plain 0
quiet plain
picture plain rgbw 1.778 "four quadrants, the right way up"
grep -qx 'capture: "Quad" 640x360 (copy)' "$work/plain.err"; check "plain: the start line" $?
grep -qx 'detect: proj=flat (fallback) layout=mono (fallback)' "$work/plain.err"
check "plain: opens flat and mono" $?
status still 0
same still plain "a window that painted once, before xrdome, shows"

# 2. Covered by another window, and half off the screen: its own contents, whole.
status cover 0
same cover plain "the picture is unchanged under another window"
status move 0
same move plain "the picture is unchanged half off the screen"

status border 0
same border plain "an X border is left out"

# 3. and 4. Resized, also to a pixel and back.
status resize 0
quiet resize
grep -q '^video texture: rgba8 800x600 ' "$work/resize.err"; check "resize: the new texture size is printed" $?
picture resize rgbw 1.333 "the resized window is whole"
status tiny 0
quiet tiny
picture tiny wbgr 1.778 "the picture returns after 1x1, and is live"
! grep -q '^video texture: rgba8 1x1 ' "$work/tiny.err"; check "tiny: no 1x1 texture" $?

# 5. Hidden: the last picture stays. Shown again: it goes on.
status hide 0
quiet hide
same hide plain "the last picture stays while the window is hidden"
status show 0
quiet show
picture show wbgr 1.778 "painting goes on once it is shown again"

# 6. and 7. Closed, replaced, and closed beside an older window.
took() { # took NAME CLIENT: seconds from the window's end to xrdome's
    awk -v a="$(sed -n 's/^closed //p' "$work/$1.client$2")" -v b="$(cat "$work/$1.end")" \
        'BEGIN { printf "%.1f", b - a }'
}
# At least the 3 s of XRD_CAP_FOLLOW_NS; the rest is room for a loaded machine.
waited() { awk -v t="$1" 'BEGIN { exit !(t >= 3 && t < 8) }'; }
status close 0
t=$(took close 1)
waited "$t"; check "close: exits after the 3 s in which a new window could open ($t s)" $?
status replace 0
quiet replace
new=$(window replace 2)
[ -n "$new" ] && [ "$new" != "$(window replace 1)" ] &&
    grep -qx "capture: the window was replaced; now $new \"Quad\" 640x360" "$work/replace.err"
check "replace: goes on with the new window ($new)" $?
picture replace wbgr 1.778 "the new window's picture is live"
status older 0
! grep -q 'replaced' "$work/older.err"; check "older: the window open for longer is not followed" $?
t=$(took older 2)
waited "$t"; check "older: exits after the wait ($t s)" $?

# 8. No match and two matches: the candidates with their ids.
status none 1
xrd_lines none | grep -q 'no window has "no-such-title" in its title' &&
    grep -qx "  $(window none 1) \"Quad\"" "$work/none.err"
check "none: names the windows that are open" $?
status two 1
xrd_lines two | grep -q '2 windows have "GAME" in their titles' &&
    grep -qx "  $(window two 1) \"Game-One\"" "$work/two.err" &&
    grep -qx "  $(window two 1 2) \"game-two\"" "$work/two.err"
check "two: names both windows" $?

# 9. 3D: the eyes differ, and a window that stopped painting sends no more frames.
sent() { sed -n 's/^depth: video stopped: \([0-9]*\) frames out,.*/\1/p' "$work/$1.err"; }
for n in paint3d stop3d; do
    status $n 0
    quiet $n
    [ "$(quads "$work/$n.ppm" | cut -d' ' -f5)" = no ]; check "$n: the eyes differ: 3D" $?
done
[ "$(quads "$work/plain.ppm" | cut -d' ' -f5)" = yes ]; check "plain: the eyes are the same: 2D" $?
a=$(sent paint3d) b=$(sent stop3d)
[ "${a:-0}" -ge 100 ] && [ "${b:-0}" -ge 10 ] && [ "$b" -lt $((a / 2)) ]
check "stop3d: a still window sends $b frames, a painting one $a" $?

# 10. A window that is gone before xrdome starts, or goes while it does.
status gone 1
xrd_lines gone | grep -q "there is no window $(window gone 1)"; check "gone: says so" $?
for ms in 0 60 120 250; do
    n=vanish$ms
    case $(rc "$n") in
    0) grep -q '^capture: the window closed;' "$work/$n.err" ;;
    1) [ "$(xrd_lines "$n" | wc -l)" -eq 1 ] ;;
    *) false ;;
    esac
    check "$n: a window that closes during the start: exit $(rc "$n") with the reason" $?
done

# A title cannot drive the terminal, neither at the start nor with I.
status title 0
grep -qx 'capture: "a?\[31mb" 640x360 (copy)' "$work/title.err" &&
    grep -qx 'info: window: a?\[31mb' "$work/title.err"
check "title: control characters are replaced" $?
! grep -q "$esc" "$work/title.err"; check "title: no escape character is printed" $?

# Without --capture-copy: software GL cannot import, so one warning and the same picture.
status fallback 0
if grep -q '^capture: "Quad" 640x360 (egl)$' "$work/fallback.err"; then
    quiet fallback # a Mesa that can
else
    [ "$(xrd_lines fallback)" = "xrdome: warning: capture: copying through the CPU" ]
    check "fallback: one warning" $?
fi
same fallback plain "the same picture"

# pick: the window clicked; the right button and Escape cancel.
status click 0
same click plain "the clicked window is shown"
for n in right escape; do
    status $n 1
    xrd_lines $n | grep -qx 'xrdome: --capture pick: cancelled'; check "$n: cancels pick" $?
done

exit $fail
