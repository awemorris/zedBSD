#!/bin/sh
# Checks transferred max-height and min-height constraints through aspect-ratio
# on grid items for both pixel and percentage limits, plus non-target guards.
# Last line: browser-grid-aspect-ratio-max-height-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-grid-aspect-ratio-max-height-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-grid-aspect-ratio-max-height-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-grid-aspect-ratio-max-height.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>grid-aspect-ratio-max-height</title>
<style>
body{margin:0;font:16px/20px monospace}
.g{display:grid;width:300px;margin-bottom:20px}
</style>
<div class="g" id="r1" style="height:100px"><div style="aspect-ratio:2;max-height:50%"></div></div>
<div class="g" id="r2" style="height:100px;align-items:start"><div style="aspect-ratio:2;max-height:50%"></div></div>
<div class="g" id="r3"><div style="aspect-ratio:2;max-height:50%"></div></div>
<div class="g" id="r4" style="height:100px;justify-items:start"><div style="aspect-ratio:2;max-height:50%">ab</div></div>
<div class="g" id="r5" style="height:100px"><div style="aspect-ratio:2;max-height:40px"></div></div>
<div class="g" id="r6" style="height:400px"><div style="aspect-ratio:2;min-height:50%"></div></div>
<div class="g" id="r7" style="height:100px"><div style="aspect-ratio:2;max-height:40px;min-width:100px"></div></div>
<div class="g" id="r8" style="height:100px"><div style="aspect-ratio:2;max-height:40px;width:200px"></div></div>
<div class="g" id="r9" style="height:100px"><div style="aspect-ratio:2;max-height:40px;box-sizing:border-box;padding:10px"></div></div>
<div class="g" id="r10" style="height:100px"><div style="aspect-ratio:2;min-height:80px;max-height:40px"></div></div>
<div class="g" id="r11" style="height:200px;align-items:start;justify-items:start"><div style="aspect-ratio:3/2;min-height:50%;box-sizing:border-box;padding:10px"></div></div>
<script>
for (const g of document.querySelectorAll('.g')) {
	const p = g.getBoundingClientRect();
	const c = g.firstElementChild.getBoundingClientRect();
	console.log('AR ' + g.id + ' ' + (c.left - p.left).toFixed(1) + ',' + (c.top - p.top).toFixed(1) + ',' + c.width.toFixed(1) + ',' + c.height.toFixed(1));
}
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'AR .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
AR r1 0.0,0.0,150.0,75.0
AR r2 0.0,0.0,150.0,75.0
AR r3 0.0,0.0,150.0,75.0
AR r4 0.0,0.0,100.0,50.0
AR r5 0.0,0.0,80.0,40.0
AR r6 0.0,0.0,800.0,400.0
AR r7 0.0,0.0,100.0,40.0
AR r8 0.0,0.0,200.0,40.0
AR r9 0.0,0.0,80.0,40.0
AR r10 0.0,0.0,160.0,80.0
AR r11 0.0,0.0,150.0,100.0
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-grid-aspect-ratio-max-height-host-test: PASS"
	exit 0
fi
echo "browser-grid-aspect-ratio-max-height-host-test: FAIL"
exit 1
