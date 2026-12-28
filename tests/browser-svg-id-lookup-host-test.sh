#!/bin/sh
# Checks which element a url(#id) of an inline svg names: the first one in tree order of several with the
# id, one whose id a script gave or that a script put before it, one in the same
# shadow tree, and one of an svg image's own document.
# Last line: browser-svg-id-lookup-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-id-lookup-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-svg-id-lookup-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/$name.XXXXXX")}
mkdir -p "$work" || exit 1

# Squares of 20 pixels in a row, each filled with green when its reference is found right.
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
body { margin: 0; background: white; }
svg, img, span { position: absolute; top: 0; width: 20px; height: 20px; }
.defs { width: 0; height: 0; }
</style>
<div id=early></div>
<svg class=defs>
<linearGradient id=twice><stop stop-color="lime"/></linearGradient>
<linearGradient id=twice><stop stop-color="red"/></linearGradient>
<linearGradient id=unnamed-yet class=given><stop stop-color="lime"/></linearGradient>
<linearGradient id=before><stop stop-color="red"/></linearGradient>
<linearGradient id=inside><stop stop-color="red"/></linearGradient>
</svg>
<svg style="left:0"><rect width=20 height=20 fill="url(#twice)"/></svg>
<svg style="left:20px"><rect width=20 height=20 fill="url(#given)"/></svg>
<svg style="left:40px"><rect width=20 height=20 fill="url(#before)"/></svg>
<span id=host style="left:60px"></span>
<img style="left:80px" src="data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='20' height='20'><linearGradient id='twice'><stop stop-color='lime'/></linearGradient><rect width='20' height='20' fill='url(%23twice)'/></svg>">
<script>
document.getElementById('host').attachShadow({ mode: 'open' }).innerHTML =
    '<svg width=20 height=20><linearGradient id=inside><stop stop-color="lime"/></linearGradient>' +
    '<rect width=20 height=20 fill="url(#inside)"/></svg>';
document.querySelector('.given').id = 'given';
document.getElementById('early').innerHTML =
    '<svg class=defs><linearGradient id=before><stop stop-color="lime"/></linearGradient></svg>';
</script>
HTML

timeout 30 "$browser" --render --settle-ms=300 --width=200 --height=40 --output="$work/page.ppm" "$work/page.html" > "$work/page.out" 2>&1 || {
	echo "$name: FAIL (render)"
	exit 1
}

/usr/bin/python3 -I - "$work/page.ppm" <<'PY' || { echo "$name: FAIL"; exit 1; }
import sys

data = open(sys.argv[1], 'rb').read().split(b'\n', 3)
width = int(data[1].split()[0])
failed = 0
for index, what in enumerate(['first of two', 'id given', 'put before', 'shadow tree', 'image']):
    at = (10 * width + index * 20 + 10) * 3
    colour = tuple(data[3][at:at + 3])
    if colour != (0, 255, 0):
        print('%s: %r' % (what, colour))
        failed = 1
sys.exit(failed)
PY
echo "$name: PASS"
