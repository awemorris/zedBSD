#!/bin/sh
# Checks on the Linux host that a gradient over a box of more pixels than one
# bitmap may have is painted: a linear one at an angle, a radial one with a
# length in pixels and a conic one, each where a scrolled box shows it, by the
# CPU and by the GPU, and cut to the text of its box.
# Last line: browser-gradient-huge-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-gradient-huge-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-gradient-huge.XXXXXX")}
name=browser-gradient-huge-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# Four scrollers of 100 by 100, each of a box of 400 by 200000 pixels: 80 million of them.
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<style>
  body { margin: 0; background: #fff; }
  .s { position: absolute; top: 0; width: 100px; height: 100px; overflow: hidden; }
  .b { width: 400px; height: 200000px; }
</style>
<div class="s" style="left:0"><div class="b" style="background:linear-gradient(170deg, #f00, #00f)"></div></div>
<div class="s" style="left:100px"><div class="b" style="background:radial-gradient(100000px 100000px at 0 0, #f00, #00f)"></div></div>
<div class="s" style="left:200px"><div class="b" style="background:conic-gradient(from 90deg at 200px 100000px, #0a0 0 50%, #00f 50% 100%)"></div></div>
<div class="s" style="left:300px"><div class="b" style="background:linear-gradient(170deg, #f00, #00f);background-clip:text;color:transparent;font:200px/200px monospace;padding-top:49900px;box-sizing:border-box">&#x2588;&#x2588;</div></div>
<script>
document.querySelectorAll('.s').forEach(function (s, i) { s.scrollTop = i === 2 ? 150000 : 50000; });
</script>
HTML

# The colours a quarter, half and three quarters of the way down: each within 3 of what the gradient's definition gives there.
check() {
	/usr/bin/python3 -I - "$1" "$2" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
_, size, _, pixels = data.split(b'\n', 3)
width, height = map(int, size.split())
want = [(50, 50, (191, 0, 64), 'linear'), (150, 50, (127, 0, 128), 'radial'),
        (250, 50, (0, 170, 0), 'conic'), (350, 75, (191, 0, 64), 'text')]
bad = 0
for x, y, color, what in want:
    at = (y * width + x) * 3
    got = tuple(pixels[at:at + 3])
    if any(abs(a - b) > 3 for a, b in zip(got, color)):
        print('%s %s: got %s want %s' % (sys.argv[2], what, got, color))
        bad = 1
sys.exit(bad)
PY
}

for mode in render render-gpu; do
	if ! timeout 120 "$browser" --$mode --settle-ms=500 --width=400 --height=100 --output="$work/$mode.ppm" "$work/page.html" 2> "$work/$mode.log"; then
		echo "$mode: did not draw"
		status=1
		continue
	fi
	check "$work/$mode.ppm" "$mode" || status=1
done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
