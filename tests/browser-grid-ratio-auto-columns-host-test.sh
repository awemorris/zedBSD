#!/bin/sh
# Checks the automatic columns of a grid whose item has an aspect-ratio and an
# auto height: the columns share the free width from what each item contributes
# through the height of the rows, in a grid of an automatic height and in one
# of a definite height, and a maximum height of the item limits, through the
# ratio, what its content contributes.  The sizes are those of Chromium.
# Last line: browser-grid-ratio-auto-columns-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-grid-ratio-auto-columns-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-grid-ratio-auto-columns-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-grid-ratio-auto-columns.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>grid-ratio-auto-columns</title>
<style>
body{margin:0}
.g{display:grid;width:312px;margin-bottom:8px}
b{display:block;width:100px;height:18px}
i{display:block;width:64px;height:32px}
u{display:inline-block;width:32px;height:16px;vertical-align:top}
.t{font-size:0;line-height:0}
</style>
<script>
const items = [
	['aspect-ratio:1', ''], ['aspect-ratio:1', '<i></i>'], ['aspect-ratio:1;max-width:80px', ''],
	['aspect-ratio:1;min-width:120px', ''], ['aspect-ratio:1;max-height:60px', '<i></i>'],
	['aspect-ratio:1;max-height:60px', '<u></u> <u></u>'],
	['aspect-ratio:1;justify-self:start', ''], ['aspect-ratio:1;align-self:start', ''], ['aspect-ratio:2;height:50px', ''],
];
const grids = ['auto auto', 'auto 1fr', '1fr 1fr', 'max-content auto', 'auto auto;height:120px'];
for (const grid of grids) {
	for (const [style, inner] of items) {
		if (grid.includes('height') && (inner && !style.includes('max-height') || style.includes('min-width')))
			continue;
		const g = document.createElement('div');
		g.className = 'g';
		g.style.cssText = 'grid-template-columns:' + grid;
		g.innerHTML = '<div class="t" style="' + style + '">' + inner + '</div><div><b></b></div>';
		document.body ? document.body.append(g) : document.documentElement.append(g);
		const box = g.firstChild.getBoundingClientRect();
		console.log('GR ' + grid + ' | ' + style + ' | ' + inner.length + ' | ' + getComputedStyle(g).gridTemplateColumns + ' | ' + box.width + 'x' + box.height);
	}
}
</script>
PAGE
cat > "$work/expected" <<'WANT'
GR auto auto | aspect-ratio:1 | 0 | 159px 153px | 159x159
GR auto auto | aspect-ratio:1 | 7 | 175px 137px | 175x175
GR auto auto | aspect-ratio:1;max-width:80px | 0 | 146px 166px | 80x80
GR auto auto | aspect-ratio:1;min-width:120px | 0 | 189px 123px | 189x189
GR auto auto | aspect-ratio:1;max-height:60px | 7 | 138px 174px | 60x60
GR auto auto | aspect-ratio:1;max-height:60px | 15 | 136px 176px | 60x60
GR auto auto | aspect-ratio:1;justify-self:start | 0 | 115px 197px | 18x18
GR auto auto | aspect-ratio:1;align-self:start | 0 | 106px 206px | 106x106
GR auto auto | aspect-ratio:2;height:50px | 0 | 156px 156px | 100x50
GR auto 1fr | aspect-ratio:1 | 0 | 18px 294px | 18x18
GR auto 1fr | aspect-ratio:1 | 7 | 64px 248px | 64x64
GR auto 1fr | aspect-ratio:1;max-width:80px | 0 | 18px 294px | 18x18
GR auto 1fr | aspect-ratio:1;min-width:120px | 0 | 120px 192px | 120x120
GR auto 1fr | aspect-ratio:1;max-height:60px | 7 | 64px 248px | 60x60
GR auto 1fr | aspect-ratio:1;max-height:60px | 15 | 60px 252px | 60x60
GR auto 1fr | aspect-ratio:1;justify-self:start | 0 | 18px 294px | 18x18
GR auto 1fr | aspect-ratio:1;align-self:start | 0 | 0px 312px | 0x0
GR auto 1fr | aspect-ratio:2;height:50px | 0 | 100px 212px | 100x50
GR 1fr 1fr | aspect-ratio:1 | 0 | 156px 156px | 156x156
GR 1fr 1fr | aspect-ratio:1 | 7 | 156px 156px | 156x156
GR 1fr 1fr | aspect-ratio:1;max-width:80px | 0 | 156px 156px | 80x80
GR 1fr 1fr | aspect-ratio:1;min-width:120px | 0 | 156px 156px | 156x156
GR 1fr 1fr | aspect-ratio:1;max-height:60px | 7 | 156px 156px | 60x60
GR 1fr 1fr | aspect-ratio:1;max-height:60px | 15 | 156px 156px | 60x60
GR 1fr 1fr | aspect-ratio:1;justify-self:start | 0 | 156px 156px | 18x18
GR 1fr 1fr | aspect-ratio:1;align-self:start | 0 | 156px 156px | 156x156
GR 1fr 1fr | aspect-ratio:2;height:50px | 0 | 156px 156px | 100x50
GR max-content auto | aspect-ratio:1 | 0 | 18px 294px | 18x18
GR max-content auto | aspect-ratio:1 | 7 | 64px 248px | 64x64
GR max-content auto | aspect-ratio:1;max-width:80px | 0 | 18px 294px | 18x18
GR max-content auto | aspect-ratio:1;min-width:120px | 0 | 120px 192px | 120x120
GR max-content auto | aspect-ratio:1;max-height:60px | 7 | 64px 248px | 60x60
GR max-content auto | aspect-ratio:1;max-height:60px | 15 | 60px 252px | 60x60
GR max-content auto | aspect-ratio:1;justify-self:start | 0 | 18px 294px | 18x18
GR max-content auto | aspect-ratio:1;align-self:start | 0 | 0px 312px | 0x0
GR max-content auto | aspect-ratio:2;height:50px | 0 | 100px 212px | 100x50
GR auto auto;height:120px | aspect-ratio:1 | 0 | 166px 146px | 166x166
GR auto auto;height:120px | aspect-ratio:1;max-width:80px | 0 | 146px 166px | 80x80
GR auto auto;height:120px | aspect-ratio:1;max-height:60px | 7 | 138px 174px | 60x60
GR auto auto;height:120px | aspect-ratio:1;max-height:60px | 15 | 136px 176px | 60x60
GR auto auto;height:120px | aspect-ratio:1;justify-self:start | 0 | 166px 146px | 120x120
GR auto auto;height:120px | aspect-ratio:1;align-self:start | 0 | 106px 206px | 106x106
GR auto auto;height:120px | aspect-ratio:2;height:50px | 0 | 156px 156px | 100x50
WANT
timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'GR .*' "$work/out" > "$work/actual"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-grid-ratio-auto-columns-host-test: PASS"
else
	echo "browser-grid-ratio-auto-columns-host-test: FAIL"
	exit 1
fi
