#!/bin/sh
# Checks that SVG images with extreme aspect ratios (such as viewBox="0 0 4000 1"
# or "0 0 1 4000") still decode and render when scaled down to the bitmap bound,
# keeping the shorter side at least 1 px.
# Last line: browser-svg-extreme-viewbox-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-extreme-viewbox-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-svg-extreme-viewbox-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-svg-extreme-viewbox.XXXXXX") || exit 1
fi

cat > "$work/wide.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 4000 1" preserveAspectRatio="none">
  <rect width="4000" height="1" fill="red"/>
</svg>
SVG

cat > "$work/tall.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1 4000" preserveAspectRatio="none">
  <rect width="1" height="4000" fill="blue"/>
</svg>
SVG

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>svg-extreme-viewbox</title>
<style>body{margin:0;background:white}img{display:block}</style>
<img id="i1" src="wide.svg" style="width:120px;height:20px">
<img id="i2" src="tall.svg" style="width:20px;height:120px">
<script>
window.addEventListener('load', () => {
	const a = document.getElementById('i1');
	const b = document.getElementById('i2');
	console.log('OK ' + a.complete + ':' + (a.naturalWidth > 0) + ' ' + b.complete + ':' + (b.naturalHeight > 0));
});
</script>
PAGE

"$browser" --run --settle-ms=300 "$work/page.html" > "$work/run.out" 2>&1 || {
	echo "browser-svg-extreme-viewbox-host-test: FAIL (run)"
	exit 1
}
"$browser" --render --settle-ms=300 --width=140 --height=150 --output="$work/out.ppm" "$work/page.html" >/dev/null 2>&1 || {
	echo "browser-svg-extreme-viewbox-host-test: FAIL (render)"
	exit 1
}

python3 - "$work/run.out" "$work/out.ppm" <<'PY' || { echo "browser-svg-extreme-viewbox-host-test: FAIL"; exit 1; }
import sys
out = open(sys.argv[1]).read()
if 'OK true:true true:true' not in out:
    print('bad run:', out)
    sys.exit(1)
with open(sys.argv[2], 'rb') as f:
    f.readline()
    l = f.readline()
    while l.startswith(b'#'):
        l = f.readline()
    w, h = map(int, l.split())
    f.readline()
    data = f.read()
def px(x, y):
    i = (y * w + x) * 3
    return (data[i], data[i+1], data[i+2])
p1 = px(60, 10)
p2 = px(10, 80)
if p1 != (255, 0, 0):
    print('bad p1:', p1)
    sys.exit(1)
if p2 != (0, 0, 255):
    print('bad p2:', p2)
    sys.exit(1)
PY
echo "browser-svg-extreme-viewbox-host-test: PASS"
