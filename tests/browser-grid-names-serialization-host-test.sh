#!/bin/sh
# Checks grid-template shorthand serialization with line names, span calc()
# rounding below one, escaped grid-line omission, and subgrid ancestor area
# inheritance on the Linux host.
# Last line: browser-grid-names-serialization-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-grid-names-serialization-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$root/build/tmp/browser-grid-names-serialization}
name=browser-grid-names-serialization-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
body { margin: 0; }
.g-outer {
	display: grid;
	grid-template-columns: repeat(10, 20px);
	grid-template-rows: 20px;
	grid-template-areas: "a a a a a a a a a a";
}
.g-sub1 {
	display: grid;
	grid-template-columns: subgrid;
	grid-column: 6 / span 5;
}
.item1 { grid-column: a; height: 20px; }

.g-gp {
	display: grid;
	grid-template-columns: repeat(10, 20px);
	grid-template-rows: 20px;
	grid-template-areas: ". . . . . . a a a a";
}
.g-parent {
	display: grid;
	grid-template-columns: subgrid;
	grid-column: 7 / span 4;
	grid-template-areas: ". a a .";
}
.g-child {
	display: grid;
	grid-template-columns: subgrid;
	grid-column: 1 / span 4;
}
.item2 { grid-column: a; height: 20px; }

.g-nooverlap {
	display: grid;
	grid-template-columns: repeat(4, 20px);
	grid-template-rows: 20px;
	grid-template-areas: "a a . .";
}
.g-sub-right {
	display: grid;
	grid-template-columns: subgrid;
	grid-column: 3 / span 2;
}
.item3 { grid-column: a; height: 20px; }

.g-row-outer {
	display: grid;
	grid-template-columns: 20px 20px;
	grid-template-rows: repeat(4, 20px);
	grid-template-areas: "r r" "r r" "r r" "r r";
}
.g-row-sub {
	display: grid;
	grid-template-rows: subgrid;
	grid-template-columns: 20px 20px;
	grid-auto-columns: 15px;
	grid-column: 1 / span 2;
	grid-row: 2 / span 3;
}
.item4 { grid-row: r; }
.item5 { grid-column: r; height: 10px; }

.g-rtl-outer {
	display: grid;
	direction: rtl;
	width: 120px;
	grid-template-columns: repeat(6, 20px);
	grid-template-rows: 20px;
	grid-template-areas: "a a a . . .";
}
.g-ltr-sub {
	display: grid;
	direction: ltr;
	grid-template-columns: subgrid;
	grid-column: 2 / span 4;
}
.item6 { grid-column: a; height: 20px; }

.g-span-calc {
	display: grid;
	grid-template-columns: 30px 40px 50px;
}
.item7 { grid-column-start: span calc(-2); height: 20px; }
</style>

<div class="g-outer"><div class="g-sub1"><div id="i1" class="item1"></div></div></div>
<div class="g-gp"><div class="g-parent"><div class="g-child"><div id="i2" class="item2"></div></div></div></div>
<div class="g-nooverlap"><div class="g-sub-right"><div id="i3" class="item3"></div></div></div>
<div class="g-row-outer"><div class="g-row-sub"><div id="i4" class="item4"></div><div id="i5" class="item5"></div></div></div>
<div class="g-rtl-outer"><div class="g-ltr-sub"><div id="i6" class="item6"></div></div></div>
<div class="g-span-calc"><div id="i7" class="item7"></div></div>
<div id="d"></div>

<script>
var failed = 0;
function check(label, got, expected) {
	if (got === expected) {
		console.log("PASS " + label);
	} else {
		console.log("FAIL " + label + ": expected [" + expected + "], got [" + got + "]");
		failed = 1;
	}
}

var d = document.getElementById("d");

/* grid-template serialization with line names */
d.style.cssText = 'grid-template: "a" [a] [b] "b"';
check("tpl:merge-names", d.style.gridTemplate, '"a" [a b] "b"');

d.style.cssText = 'grid-template: [a] "a" 10px []';
check("tpl:drop-empty-bracket", d.style.gridTemplate, '[a] "a" 10px');

d.style.cssText = 'grid-template: "a" auto [a] "b" auto [b] / 10px';
check("tpl:auto-and-trailing", d.style.gridTemplate, '"a" [a] "b" [b] / 10px');

d.style.cssText = 'grid-template: "a" [a] [a] "b"';
check("tpl:keep-duplicate-names", d.style.gridTemplate, '"a" [a a] "b"');

d.style.cssText = 'grid-template-rows: [a] 10px [b] 20px [c]; grid-template-columns: 30px; grid-template-areas: "x" "y";';
check("tpl:from-longhands", d.style.gridTemplate, '[a] "x" 10px [b] "y" 20px [c] / 30px');

d.style.cssText = 'grid-template: "a"[a][b]"b"';
check("tpl:adjacent-no-space", d.style.gridTemplate, '"a" [a b] "b"');

d.style.cssText = 'grid-template-rows: repeat(2, 10px); grid-template-columns: 20px; grid-template-areas: "x" "y";';
check("tpl:reject-row-repeat", d.style.gridTemplate, '');

d.style.cssText = 'grid-template-rows: 10px; grid-template-columns: repeat(2, 20px); grid-template-areas: "x y";';
check("tpl:reject-col-repeat", d.style.gridTemplate, '');

d.style.cssText = 'grid-template-rows: 10px; grid-template-columns: subgrid; grid-template-areas: "x";';
check("tpl:reject-col-subgrid", d.style.gridTemplate, '');

d.style.cssText = 'grid-template-rows: subgrid; grid-template-columns: 10px; grid-template-areas: "x";';
check("tpl:reject-row-subgrid", d.style.gridTemplate, '');

d.style.cssText = 'grid-template-rows: [subgrid] 10px; grid-template-columns: [repeat] 20px; grid-template-areas: "x";';
check("tpl:allow-keyword-in-names", d.style.gridTemplate, '[subgrid] "x" 10px / [repeat] 20px');

var manyRows = [];
var manyAreas = [];
var expectedMany = [];
var k;
for (k = 0; k < 20; k++) {
	manyRows.push('[n' + k + '] 10px');
	manyAreas.push('"a' + k + '"');
	expectedMany.push('[n' + k + '] "a' + k + '" 10px');
}
d.style.cssText = 'grid-template-rows: ' + manyRows.join(' ') + ' [end]; grid-template-columns: 20px; grid-template-areas: ' + manyAreas.join(' ') + ';';
check("tpl:20-rows-with-names", d.style.gridTemplate, expectedMany.join(' ') + ' [end] / 20px');

d.style.cssText = 'grid: [header-bottom] "a" 10px [main-top] / 20px';
check("tpl:grid-shorthand", d.style.grid, '[header-bottom] "a" 10px [main-top] / 20px');

/* span calc() below 1 */
d.style.cssText = 'grid-column-start: span calc(0)';
check("span:calc-0-decl", d.style.gridColumnStart, 'span calc(0)');
check("span:calc-0-comp", getComputedStyle(d).gridColumnStart, 'span 1');

d.style.cssText = 'grid-column-start: span calc(-2)';
check("span:calc-neg2-decl", d.style.gridColumnStart, 'span calc(-2)');
check("span:calc-neg2-comp", getComputedStyle(d).gridColumnStart, 'span 1');

d.style.cssText = 'grid-column-start: span calc(0.4)';
check("span:calc-0.4-decl", d.style.gridColumnStart, 'span calc(0)');
check("span:calc-0.4-comp", getComputedStyle(d).gridColumnStart, 'span 1');

d.style.cssText = 'grid-column-start: span calc(-2) foo';
check("span:calc-neg2-name-decl", d.style.gridColumnStart, 'span calc(-2) foo');
check("span:calc-neg2-name-comp", getComputedStyle(d).gridColumnStart, 'span foo');

d.style.cssText = 'grid-column-start: span calc(2)';
check("span:calc-2-decl", d.style.gridColumnStart, 'span 2');
check("span:calc-2-comp", getComputedStyle(d).gridColumnStart, 'span 2');

d.style.cssText = 'grid-column-start: 3; grid-column-start: span 0; grid-column-start: span -1;';
check("span:literal-nonpos-invalid", d.style.gridColumnStart, '3');

/* Escaped grid-line omission */
d.style.cssText = 'grid-area: \\31 st / \\31 st';
check("esc:area-same", d.style.gridArea, '\\31 st');

d.style.cssText = 'grid-area: \\31 st / a';
check("esc:area-two", d.style.gridArea, '\\31 st / a');

d.style.cssText = 'grid-row: \\31 st / \\31 st';
check("esc:row-same", d.style.gridRow, '\\31 st');

d.style.cssText = 'grid-row-start: \\31 st; grid-row-end: \\32 nd;';
check("esc:row-diff-text", d.style.gridRow, '\\31 st / \\32 nd');

d.style.cssText = 'grid-row-start: 1 \\31 st; grid-row-end: 1 \\31 st;';
check("esc:row-number-ident", d.style.gridRow, '1 \\31 st / 1 \\31 st');

/* Layout checks for subgrid area inheritance and span calc(-2) */
function rectStr(id) {
	var r = document.getElementById(id).getBoundingClientRect();
	return Math.round(r.left) + ',' + Math.round(r.top) + ',' + Math.round(r.width) + ',' + Math.round(r.height);
}
var r1 = document.getElementById('i1').getBoundingClientRect();
check("subgrid:clamped-partial", Math.round(r1.left) + ',' + Math.round(r1.width), '100,100');

var r2 = document.getElementById('i2').getBoundingClientRect();
check("subgrid:grandparent-and-parent", Math.round(r2.left) + ',' + Math.round(r2.width), '120,60');

var r3 = document.getElementById('i3').getBoundingClientRect();
check("subgrid:non-overlapping-not-area", String(Math.round(r3.width)), '20');

var r4 = document.getElementById('i4').getBoundingClientRect();
var r4p = document.querySelector('.g-row-sub').getBoundingClientRect();
check("subgrid:row-axis-area", Math.round(r4.top - r4p.top) + ',' + Math.round(r4.height), '0,60');

var r5 = document.getElementById('i5').getBoundingClientRect();
check("subgrid:non-subgrid-axis-no-inherit", Math.round(r5.left) + ',' + Math.round(r5.width), '55,15');

var r6 = document.getElementById('i6').getBoundingClientRect();
check("subgrid:flipped-direction", Math.round(r6.left) + ',' + Math.round(r6.width), '60,40');

var r7 = document.getElementById('i7').getBoundingClientRect();
check("span:calc-neg2-layout", String(Math.round(r7.width)), '30');

console.log("DONE " + (failed === 0 ? "PASS" : "FAIL"));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=600 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
