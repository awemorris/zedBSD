#!/bin/sh
# Checks CSS all shorthand and CSS-wide keywords (initial, unset, inherit,
# revert, revert-layer), !important, :root, and var() with CSS zoom
# (CSS Cascading and Inheritance 5 sections 3.1 and 7.3; CSS Viewport).
# Last line: browser-all-zoom-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-all-zoom-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-all-zoom-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-all-zoom.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>all and zoom</title>
<style>
:root { zoom: 2; }
:root { zoom: unset; }
body { margin: 0; }
@layer base { .rl { zoom: 2; width: 50px; height: 20px; } }
@layer top  { .rl { zoom: 3; all: revert-layer; } }
@layer l1   { .rl2 { zoom: 2; width: 50px; height: 20px; } }
@layer l2   { .rl2 { zoom: 4; zoom: revert-layer; } }
.box { width: 50px; height: 20px; zoom: 2; }
.u   { all: unset; display: block; width: 50px; height: 20px; }
.i   { all: initial; display: block; width: 50px; height: 20px; }
.r   { all: revert; display: block; width: 50px; height: 20px; }
.zi  { zoom: initial; }
.zu  { zoom: unset; }
.inh { zoom: inherit; }
.z0  { zoom: 0; }
.zn  { zoom: normal; }
.zp  { zoom: 150%; }
.imp { zoom: 3 !important; }
.imp_over { zoom: 1; }
.vu  { --z: unset; zoom: var(--z); }
.vn  { --z: 3; zoom: var(--z); }
</style>
<div class="box u" id="t_unset"></div>
<div class="box i" id="t_initial"></div>
<div class="box r" id="t_revert"></div>
<div class="rl" id="t_revlayer"></div>
<div class="rl2" id="t_zoom_revlayer"></div>
<div class="box zi" id="t_zoom_init"></div>
<div class="box zu" id="t_zoom_unset"></div>
<div style="zoom:2"><div class="box" style="zoom:3"><div class="box inh" id="t_zoom_inh"></div></div></div>
<div class="box z0" id="t_z0"></div>
<div class="box zn" id="t_zn"></div>
<div class="box zp" id="t_zp"></div>
<div class="box imp imp_over" id="t_imp"></div>
<div class="box imp" style="all: unset; display: block; width: 50px; height: 20px;" id="t_imp_all"></div>
<div class="box vu" id="t_var_unset"></div>
<div class="box vn" id="t_var_num"></div>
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

check('root', getComputedStyle(document.documentElement).zoom, '1');

var cases = [
	['t_unset', '1 | 50'],
	['t_initial', '1 | 50'],
	['t_revert', '1 | 50'],
	['t_revlayer', '2 | 100'],
	['t_zoom_revlayer', '2 | 100'],
	['t_zoom_init', '1 | 50'],
	['t_zoom_unset', '1 | 50'],
	['t_zoom_inh', '3 | 900'],
	['t_z0', '1 | 50'],
	['t_zn', '1 | 50'],
	['t_zp', '1.5 | 75'],
	['t_imp', '3 | 150'],
	['t_imp_all', '3 | 150'],
	['t_var_unset', '1 | 50'],
	['t_var_num', '3 | 150']
];
for (var i = 0; i < cases.length; i++) {
	var el = document.getElementById(cases[i][0]);
	var cs = getComputedStyle(el);
	var b = el.getBoundingClientRect();
	check(cases[i][0], cs.zoom + ' | ' + r2(b.width), cases[i][1]);
}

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
