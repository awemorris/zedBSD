#!/bin/sh
# Checks that size-less SVG images (viewBox-only or neither viewBox nor dimensions)
# size to the background positioning area per CSS Backgrounds 3, and report
# default-object-sized naturalWidth/naturalHeight.
# Last line: browser-svg-sizeless-background-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-sizeless-background-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-svg-sizeless-background-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-svg-sizeless-background.XXXXXX") || exit 1
fi

cat > "$work/vb24.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24"><rect width="24" height="24" fill="green"/></svg>
SVG

cat > "$work/bare.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg"><rect width="100%" height="100%" fill="blue"/></svg>
SVG

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>svg-sizeless-background</title>
<style>body{margin:0;background:white}</style>
<div id="bg1" style="width:120px;height:60px;background-image:url(vb24.svg);background-repeat:no-repeat"></div>
<div id="bg2" style="width:120px;height:60px;background-image:url(bare.svg);background-repeat:no-repeat"></div>
<img id="i1" src="vb24.svg" style="width:20px;height:20px">
<script>
window.addEventListener('load', () => {
	const i = document.getElementById('i1');
	console.log('NAT ' + i.naturalWidth + 'x' + i.naturalHeight);
});
</script>
PAGE

"$browser" --run --settle-ms=300 "$work/page.html" > "$work/run.out" 2>&1 || {
	echo "browser-svg-sizeless-background-host-test: FAIL (run)"
	exit 1
}
"$browser" --render --settle-ms=300 --width=140 --height=150 --output="$work/out.ppm" "$work/page.html" >/dev/null 2>&1 || {
	echo "browser-svg-sizeless-background-host-test: FAIL (render)"
	exit 1
}

python3 - "$work/run.out" "$work/out.ppm" <<'PY' || { echo "browser-svg-sizeless-background-host-test: FAIL"; exit 1; }
import sys
out = open(sys.argv[1]).read()
if 'NAT 150x150' not in out:
    print('bad nat:', out)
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
# bg1: 120x60 area, 1:1 viewBox -> 60x60 green square at top-left
if px(10, 10) != (0, 128, 0) or px(50, 50) != (0, 128, 0) or px(100, 30) != (255, 255, 255):
    print('bad bg1:', px(10, 10), px(50, 50), px(100, 30))
    sys.exit(1)
# bg2: 120x60 area, no ratio -> fills full 120x60 blue
if px(10, 80) != (0, 0, 255) or px(100, 100) != (0, 0, 255):
    print('bad bg2:', px(10, 80), px(100, 100))
    sys.exit(1)
PY
echo "browser-svg-sizeless-background-host-test: PASS"
