#!/bin/sh
# Checks that the old and the new image of a view transition add up
# (plus-lighter in an isolated pair), drawn by the CPU and by the GPU: a
# place both show in one color keeps it all the way, and what the author's
# rules give the pair and the images is kept.
# Last line: browser-view-transition-blend-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-view-transition-blend-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-view-transition-blend-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/$name.XXXXXX")}
mkdir -p "$work" || exit 1

# Squares of 40 pixels, 50 pixels apart, each a name of its own, half way through a fade that is held there.
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><style>
body { margin: 0; background: white; }
div { position: absolute; top: 0; width: 40px; height: 40px; background: #008000; }
#a { left: 0; view-transition-name: a; }
#b { left: 50px; view-transition-name: b; background: #f00; }
#b.after { background: #00f; }
#c { left: 100px; view-transition-name: c; }
#d { left: 150px; view-transition-name: d; }
#e { left: 200px; view-transition-name: e; }
#e.after { view-transition-name: none; visibility: hidden; }
@keyframes hide { from, to { opacity: 0.5; } }
::view-transition-group(*), ::view-transition-old(*), ::view-transition-new(*) {
	animation-duration: 10000s; animation-delay: -5000s; animation-timing-function: linear;
}
::view-transition-old(c), ::view-transition-new(c) { animation-name: hide; }
::view-transition-image-pair(d) { isolation: auto; }
</style><div id="a"></div><div id="b"></div><div id="c"></div><div id="d"></div><div id="e"></div>
<script>
document.startViewTransition(function () {
	document.getElementById('b').className = 'after';
	document.getElementById('e').className = 'after';
});
</script>
HTML

status=0
for mode in render render-gpu; do
	timeout 60 "$browser" --$mode --settle-ms=500 --width=300 --height=40 --output="$work/$mode.ppm" "$work/page.html" > "$work/$mode.out" 2>&1 || {
		echo "$name: FAIL ($mode)"
		exit 1
	}
	/usr/bin/python3 -I - "$work/$mode.ppm" "$mode" <<'PY' || status=1
import sys

data = open(sys.argv[1], 'rb').read().split(b'\n', 3)
width = int(data[1].split()[0])
failed = 0
for index, (what, want) in enumerate([('one color', (0, 128, 0)), ('two colors', (128, 0, 128)),
                                      ('own animation', (64, 160, 64)), ('no isolation', (0, 128, 0)),
                                      ('only old', (128, 192, 128))]):
    at = (20 * width + index * 50 + 20) * 3
    colour = tuple(data[3][at:at + 3])
    if any(abs(a - b) > 1 for a, b in zip(colour, want)):
        print('%s %s: %r, not %r' % (sys.argv[2], what, colour, want))
        failed = 1
sys.exit(failed)
PY
done
[ $status -eq 0 ] || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
