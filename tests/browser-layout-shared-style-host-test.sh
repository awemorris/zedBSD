#!/bin/sh
# Checks the style that boxes of the same computed style share (box_new in
# layout/box.c) on the Linux host: many such boxes take little memory, and a
# box whose style changes alone does not change the others.
# Last line: browser-layout-shared-style-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-layout-shared-style-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-layout-shared-style}
name=browser-layout-shared-style-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# Says whether a number is below its bound.
below() {
	if [ -n "$2" ] && [ "$2" -lt "$3" ]; then
		echo "PASS $1: $2"
	else
		echo "FAIL $1: got ${2:-nothing}, want below $3"
		status=1
	fi
}

# Five thousand elements of one style: few copies of the style, and the layout's memory for each element is its box's.
awk 'BEGIN { print "<!doctype html><body>"; for (i = 0; i < 5000; i++) print "<i></i>"; }' > "$work/many.html"
timeout 60 "$browser" --run --stats --settle-ms=100 "$work/many.html" > "$work/many.out" 2>&1
owned=$(tr ' ' '\n' < "$work/many.out" | sed -n 's/^layout\.styles\.owned\.count=//p' | tail -n 1)
bytes=$(tr ' ' '\n' < "$work/many.out" | sed -n 's/^layout\.arena\.bytes=//p' | tail -n 1)
below "styles copied" "$owned" 100
below "layout bytes for an element" "$((${bytes:-99999999} / 5000))" 4500

# Two boxes of one style, and then a new color, a transform and a size for the first alone, each after the first paint.
cat > "$work/alone.html" <<'HTML'
<!doctype html>
<style>body { margin: 0 } div { width: 40px; height: 40px; background: #f00 } p { margin: 0; height: 40px }</style>
<div id="color"></div><div></div><p></p>
<div id="move"></div><div></div><p></p>
<div id="size"></div><div></div>
<script>
setTimeout(function () {
	color.style.background = '#00f';
	move.style.transform = 'translateX(60px)';
	setTimeout(function () { size.style.width = '90px'; }, 50);
}, 50);
</script>
HTML
timeout 60 "$browser" --run --settle-ms=500 --width=200 --height=400 --output="$work/alone.ppm" "$work/alone.html" > "$work/alone.out" 2>&1
pixel() {
	got=$(tail -c +$((16 + ($3 * 200 + $2) * 3)) "$work/alone.ppm" 2>/dev/null | head -c 3 | od -An -tx1 | tr -d ' \n')
	if [ "$got" = "$4" ]; then
		echo "PASS $1"
	else
		echo "FAIL $1: got $got, want $4"
		status=1
	fi
}
pixel "new color" 20 20 0000ff
pixel "its neighbor's color" 20 60 ff0000
pixel "moved away" 20 140 ffffff
pixel "moved to" 80 140 ff0000
pixel "its neighbor stays" 20 180 ff0000
pixel "wider" 80 260 ff0000
pixel "its neighbor's width" 80 300 ffffff

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
