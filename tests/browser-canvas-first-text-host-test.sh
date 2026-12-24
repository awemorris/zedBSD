#!/bin/sh
# Checks a canvas's text before the page's first layout (page_text_system of
# page/fonts.c) on the Linux host: a canvas that is not in the document
# measures and draws at once with the fallback of a web font that is not
# there yet, asks for that font, and measures with it once it came.
# Last line: browser-canvas-first-text-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-canvas-first-text-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-canvas-first-text}
[ -x "$browser" ] || { echo "browser-canvas-first-text-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
cp userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf "$work/web.ttf" || exit 1

# The page: its first script measures and draws; the web font is of one width, the fallback is not.
cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>first text</title>
<style>@font-face { font-family: Web; src: url(web.ttf); }</style>
<script>
var canvas = document.createElement('canvas');
var pen = canvas.getContext('2d');
var data, ink, index;
function even() {
	return pen.measureText('iiii').width === pen.measureText('mmmm').width;
}
pen.font = '30px sans-serif';
console.log('TEXT plain ' + (pen.measureText('A').width > 0) + ' ' + even());
pen.fillText('A', 5, 30);
data = pen.getImageData(0, 0, 60, 40).data;
ink = 0;
for (index = 3; index < data.length; index += 4)
	ink += data[index];
console.log('TEXT ink ' + (ink > 0));
pen.font = '30px Web, sans-serif';
console.log('TEXT waiting ' + (pen.measureText('A').width > 0) + ' ' + even());
setTimeout(function () {
	console.log('TEXT come ' + (pen.measureText('A').width > 0) + ' ' + even());
}, 500);
</script>
PAGE

# What the page says, against what it must say.
timeout 60 "$browser" --run --width=500 --height=400 "$work/page.html" > "$work/out" 2>&1
grep -o 'TEXT .*' "$work/out" > "$work/said"
printf 'TEXT %s\n' 'plain true false' 'ink true' 'waiting true false' 'come true true' > "$work/expected"
if diff "$work/expected" "$work/said"; then
	echo "browser-canvas-first-text-host-test: PASS"
	exit 0
fi
echo "browser-canvas-first-text-host-test: FAIL"
exit 1
