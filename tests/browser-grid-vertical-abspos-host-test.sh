#!/bin/sh
# Checks where boxes out of the flow stand that are in vertical items of a
# grid and take their containing block from the grid's lines, and that each
# item laid out again under the same conditions comes out the same (the kept
# layouts checked against new ones), also with percentage sizes in the vertical
# box and with a vertical grid of repeated tracks.
# Last line: browser-grid-vertical-abspos-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-grid-vertical-abspos-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-grid-vertical-abspos-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-grid-vertical-abspos.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>grid-vertical-abspos</title>
<style>
body{margin:0}
.t{width:400px;margin-bottom:5px}
.g{display:grid;position:relative;grid-template:60px 90px/80px 1fr;height:150px}
.v{writing-mode:vertical-rl;grid-area:2/2}
.l{writing-mode:vertical-lr;grid-area:2/2}
.a{position:absolute;width:10px;height:12px}
.s{height:40px;width:20px}
</style>
<div class="t"><div class="g"><div class="v"><div class="a" style="grid-row:1"></div><div class="s"></div></div></div></div>
<div class="t"><div class="g"><div class="v"><div class="a" style="grid-row:1;bottom:0"></div><div class="s"></div></div></div></div>
<div class="t"><div class="g"><div class="v"><div class="a" style="grid-area:1/1/2/2;bottom:3px;right:4px"></div><div class="s"></div></div></div></div>
<div class="t"><div class="g"><div class="l"><div class="s"></div><div class="a" style="grid-area:2/1/3/2;inset:0;width:auto;height:auto"></div></div></div></div>
<div class="t" style="display:flex"><div class="g"><div class="l"><div class="s"></div><div class="a" style="grid-column:1;left:2px"></div></div></div></div>
<div class="t"><div class="v"><div class="g" style="writing-mode:vertical-rl;width:150px;height:200px"><div style="grid-area:2/2"><div class="a" style="grid-row:1;right:0;bottom:0"></div><div class="s"></div></div></div></div></div>
<div class="t" style="display:flex"><div style="display:grid;position:relative"><div style="align-self:last baseline"><div style="writing-mode:vertical-rl"><div class="a" style="grid-row:1"></div><div class="s"></div></div></div></div></div>
<div class="t" style="display:grid;grid-template-columns:50px 1fr"><div><div style="writing-mode:vertical-rl"><div class="a"></div><div style="height:50%;border:3px solid"></div></div></div></div>
<div style="display:table"><div style="display:table"><div style="display:grid"><div style="display:grid;min-height:300%;writing-mode:vertical-lr;grid-template-columns:repeat(auto-fill,40px)"></div></div></div></div>
<script>
console.log('OUT ' + [...document.querySelectorAll('.a')].map(e => {
	const r = e.getBoundingClientRect();
	return [r.x, r.y, r.width, r.height].join(',');
}).join(' '));
</script>
PAGE

cat > "$work/expected" <<'EXPECTED'
0 390,60,10,12 390,293,10,12 66,355,10,12 0,525,80,90 2,680,10,12 140,963,10,12 10,980,10,12 -4,1025,10,12
1 390,60,10,12 390,293,10,12 66,355,10,12 0,525,80,90 2,680,10,12 140,963,10,12 10,980,10,12 -4,1025,10,12
EXPECTED
: > "$work/actual"
for verify in 0 1; do
	BROWSER_LAYOUT_MEMO_VERIFY=$verify timeout 60 "$browser" --run --settle-ms=300 --width=500 --height=900 "$work/page.html" 2>&1 |
	    grep -o 'OUT .*' | sed "s/^OUT/$verify/" >> "$work/actual"
done
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-grid-vertical-abspos-host-test: PASS"
	exit 0
fi
echo "browser-grid-vertical-abspos-host-test: FAIL"
exit 1
