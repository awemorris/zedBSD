#!/bin/sh
# Checks percentage row-gap in a grid container with height:auto:
# track sizing resolves the percentage gap against the first-pass height
# before sizing flex and spanning rows, while keeping the container height.
# Last line: browser-grid-auto-height-percent-row-gap-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-grid-auto-height-percent-row-gap-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-grid-auto-height-percent-row-gap-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-grid-auto-height-percent-row-gap.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>grid-auto-height-percent-row-gap</title>
<style>
body{margin:0;font:16px/20px monospace}
.g{display:grid;width:300px;margin-bottom:200px}
</style>
<div class="g" id="g1" style="row-gap:50%;grid-template-rows:1fr 2fr"><div id="g1a" style="min-height:16px"></div><div id="g1b" style="min-height:16px"></div><div id="g1s" style="grid-row:1/span 2;grid-column:2;height:120px"></div></div>
<div class="g" id="g2" style="row-gap:20px;grid-template-rows:1fr 1fr"><div id="g2a" style="min-height:16px"></div><div id="g2b" style="min-height:16px"></div><div id="g2s" style="grid-row:1/span 2;grid-column:2;height:90px"></div></div>
<div class="g" id="g3" style="row-gap:120%;grid-template-rows:auto auto"><div id="g3a" style="min-height:16px"></div><div id="g3b" style="min-height:16px"></div><div id="g3s" style="grid-row:1/span 2;grid-column:2;height:90px"></div></div>
<div class="g" id="g4" style="height:200px;row-gap:10%;grid-template-rows:1fr 1fr"><div id="g4a" style="min-height:16px"></div><div id="g4b" style="min-height:16px"></div><div id="g4s" style="grid-row:1/span 2;grid-column:2;height:90px"></div></div>
<div class="g" id="g5" style="row-gap:120%;grid-template-rows:1fr 1fr"><div id="g5a" style="min-height:16px"></div><div id="g5b" style="min-height:16px"></div><div id="g5s" style="grid-row:1/span 2;grid-column:2;height:90px"></div></div>
<div class="g" id="g6" style="row-gap:50%;grid-template-rows:auto auto;align-content:center"><div id="g6a" style="min-height:16px"></div><div id="g6b" style="min-height:16px"></div><div id="g6s" style="grid-row:1/span 2;grid-column:2;height:90px"></div></div>
<div class="g" id="g7" style="row-gap:25%;grid-template-rows:auto auto;align-content:end"><div id="g7a" style="min-height:15px"></div><div id="g7b" style="min-height:20px"></div></div>
<script>
for (const g of document.querySelectorAll('.g')) {
	const p = g.getBoundingClientRect();
	const kids = [...g.children].map(function (c) {
		const r = c.getBoundingClientRect();
		return (r.top - p.top).toFixed(1) + ',' + r.height.toFixed(1);
	}).join(' ');
	console.log('ROW ' + g.id + ' ' + p.height.toFixed(1) + ' ' + kids);
}
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'ROW .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
ROW g1 120.0 0.0,20.0 80.0,40.0 0.0,120.0
ROW g2 90.0 0.0,35.0 55.0,35.0 0.0,90.0
ROW g3 90.0 0.0,16.0 124.0,16.0 0.0,90.0
ROW g4 200.0 0.0,90.0 110.0,90.0 0.0,90.0
ROW g5 90.0 0.0,16.0 124.0,16.0 0.0,90.0
ROW g6 90.0 0.0,22.5 67.5,22.5 0.0,90.0
ROW g7 35.0 -8.8,15.0 15.0,20.0
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-grid-auto-height-percent-row-gap-host-test: PASS"
	exit 0
fi
echo "browser-grid-auto-height-percent-row-gap-host-test: FAIL"
exit 1
