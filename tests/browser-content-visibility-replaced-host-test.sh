#!/bin/sh
# Checks that content-visibility: hidden hides the picture of an image, a video and a canvas and the document of an iframe, and that they are shown again after it.
# Last line: browser-content-visibility-replaced-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-content-visibility-replaced-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-content-visibility-replaced-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/browser-content-visibility-replaced}
mkdir -p "$work" || exit 1
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>body { margin: 0; } img, video, canvas, iframe { position: absolute; width: 50px; height: 50px; background: #008000; border: 0; } .h { content-visibility: hidden; }</style>
<div class="row"></div>
<script>
const url = "data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='50' height='50'%3E%3Crect width='50' height='50' fill='blue'/%3E%3C/svg%3E";
onload = () => {
	for (let row = 0; row < 3; row++) ['img', 'video', 'canvas', 'iframe'].forEach((name, at) => {
		const e = document.createElement(name);
		e.style.left = at * 100 + 'px';
		e.style.top = row * 100 + 'px';
		if (name === 'img') e.src = url;
		if (name === 'video') e.poster = url;
		if (name === 'canvas') { e.width = e.height = 50; const c = e.getContext('2d'); c.fillStyle = 'blue'; c.fillRect(0, 0, 50, 50); }
		if (name === 'iframe') e.srcdoc = '<body style="background: blue">';
		document.body.append(e);
		setTimeout(() => { if (row > 0) e.className = 'h'; }, 300);
		setTimeout(() => { if (row > 1) e.className = ''; }, 600);
	});
};
</script>
HTML
timeout 60 "$browser" --run --settle-ms=1500 --width=600 --height=400 --output="$work/page.ppm" "$work/page.html" > "$work/page.out" 2>&1
if [ $? -eq 0 ] && /usr/bin/python3 -I - "$work/page.ppm" <<'PY'
import sys
pixels = open(sys.argv[1], 'rb').read()[-600 * 400 * 3:]
failed = 0
for x, y, want in [(25, 25, '0000ff'), (125, 25, '0000ff'), (225, 25, '0000ff'), (325, 25, '0000ff'), (25, 125, '008000'), (125, 125, '008000'), (225, 125, '008000'), (325, 125, '008000'), (25, 225, '0000ff'), (125, 225, '0000ff'), (225, 225, '0000ff'), (325, 225, '0000ff')]:
    got = pixels[(y * 600 + x) * 3:(y * 600 + x + 1) * 3].hex()
    if got != want:
        failed = 1
        print('FAIL at %d,%d: %s, not %s' % (x, y, got, want))
sys.exit(failed)
PY
then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
