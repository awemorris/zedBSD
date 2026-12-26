#!/bin/sh
# Checks container-relative length units (cqw, cqh, cqi, cqb, cqmin, cqmax)
# under differing CSS zoom levels on containers and descendants, including
# font-size, calc() with em, writing-mode, and viewport fallback when no
# query container exists (CSS Containment 3 section 4; CSS Viewport).
# Last line: browser-zoom-container-units-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-zoom-container-units-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-zoom-container-units-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-zoom-container-units.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>zoom container units</title>
<style>
body { margin: 0; }
.cq { container-type: size; width: 200px; height: 100px; }
</style>
<div class="cq"><div style="zoom:2"><div id="t1" style="width:10cqw;height:10cqh"></div></div></div>
<div class="cq" style="zoom:2"><div id="t2" style="width:10cqw;height:10cqh"></div></div>
<div class="cq" style="zoom:2"><div style="zoom:0.5"><div id="t3" style="width:10cqw;height:10cqh"></div></div></div>
<div class="cq"><div id="t4" style="zoom:2;width:10cqw;height:10cqh"></div></div>
<div class="cq" style="zoom:2"><div id="t_diff" style="zoom:1.5;width:10cqw;height:10cqh"></div></div>
<div class="cq"><div style="zoom:2"><div id="t_font" style="font-size:5cqw;width:calc(2em + 10cqw)"></div></div></div>
<div class="cq" style="zoom:2"><div id="t_font_diff" style="zoom:0.5;font-size:5cqw;width:calc(2em + 10cqw)"></div></div>
<div style="zoom:2"><div id="t_nocq" style="width:10cqw;height:10cqh"></div></div>
<div class="cq" style="zoom:2"><div style="zoom:0.5"><div id="t_units" style="width:10cqi;height:10cqb;padding-left:10cqmin;padding-top:10cqmax"></div></div></div>
<div class="cq" style="zoom:2;writing-mode:vertical-rl"><div style="zoom:0.5"><div id="t_vert" style="width:10cqi;height:10cqb"></div></div></div>
<script>
var failed = 0;
function r2(x) { return Math.round(x * 100) / 100; }
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}

var boxCases = [
	['t1', '20px,10px | 40,20'],
	['t2', '20px,10px | 40,20'],
	['t3', '20px,10px | 20,10'],
	['t4', '20px,10px | 40,20'],
	['t_diff', '20px,10px | 60,30'],
	['t_nocq', '80px,40px | 160,80'],
	['t_vert', '10px,20px | 10,20']
];
for (var i = 0; i < boxCases.length; i++) {
	var el = document.getElementById(boxCases[i][0]);
	var cs = getComputedStyle(el);
	var b = el.getBoundingClientRect();
	var got = cs.width + ',' + cs.height + ' | ' + r2(b.width) + ',' + r2(b.height);
	check(boxCases[i][0], got, boxCases[i][1]);
}

var fontCases = [
	['t_font', '10px | 40px | 80'],
	['t_font_diff', '10px | 40px | 40']
];
for (var j = 0; j < fontCases.length; j++) {
	var fel = document.getElementById(fontCases[j][0]);
	var fcs = getComputedStyle(fel);
	var fb = fel.getBoundingClientRect();
	var fgot = fcs.fontSize + ' | ' + fcs.width + ' | ' + r2(fb.width);
	check(fontCases[j][0], fgot, fontCases[j][1]);
}

var uel = document.getElementById('t_units');
var ucs = getComputedStyle(uel);
check('t_units', ucs.width + ',' + ucs.height + ',' + ucs.paddingLeft + ',' + ucs.paddingTop, '20px,10px,10px,20px');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
