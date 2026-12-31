#!/bin/sh
# Checks the rectangles of the inline boxes and the pictures in vertical lines: each is as wide as it is painted, not as its line,
# and in sideways-lr the lines run up.
# Last line: browser-vertical-rects-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-vertical-rects-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-vertical-rects.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-vertical-rects-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>rectangles</title>
<style>
body{margin:0;font:16px/40px sans-serif}
div{height:200px}
p{margin:0}
img{width:20px;height:20px}
</style>
<div style="writing-mode:vertical-rl"><p>a<img alt="">b<span>c</span><b style="border:3px solid">d</b></p></div>
<div style="writing-mode:vertical-lr"><p>a<img alt="">b<span>c</span></p></div>
<div style="writing-mode:sideways-lr"><p><img alt="" style="margin:1px 2px 3px 4px">b<span>c</span></p></div>
<script>
let out = "RECTS";
for (const p of document.querySelectorAll("p")) {
	const line = p.getBoundingClientRect(), picture = p.querySelector("img").getBoundingClientRect();
	const span = p.querySelector("span").getBoundingClientRect(), bold = p.querySelector("b");
	const middle = (line.left + line.right) / 2;
	out += " | " + line.width + " " + Math.round(picture.width) + "x" + Math.round(picture.height);
	out += " " + (Math.abs((picture.left + picture.right) / 2 - middle) <= 1.5);
	out += " " + (span.width > 14 && span.width < 26) + " " + (span.left > line.left && span.right < line.right);
	out += " " + (picture.top < span.top);
	if (bold)
		out += " " + (bold.getBoundingClientRect().width - span.width >= 6);
}
out += " | " + (document.querySelectorAll("p")[2].getBoundingClientRect().bottom - document.querySelectorAll("img")[2].getBoundingClientRect().bottom);
console.log(out);
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'RECTS .*' "$work/out" > "$work/actual"
printf 'RECTS | 40 20x20 true true true true true | 40 20x20 true true true true | 41 20x20 false true true false | 3\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-vertical-rects-host-test: PASS"
	exit 0
fi
echo "browser-vertical-rects-host-test: FAIL"
exit 1
