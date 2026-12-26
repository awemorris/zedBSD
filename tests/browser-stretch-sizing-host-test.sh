#!/bin/sh
# Checks CSS stretch and -webkit-fill-available sizing values across parsing,
# CSS.supports, @supports, getComputedStyle, and layout contexts (CSS Sizing 4
# section 2.1 and section 4.1).
# Last line: browser-stretch-sizing-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-stretch-sizing-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-stretch-sizing-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-stretch-sizing.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<title>CSS stretch sizing</title>
<style>
  body { margin: 0; font: 16px/20px monospace; }
  .p300 { position: relative; width: 300px; height: 200px; display: flow-root; }
  .pindef { position: relative; width: fit-content; }
  .at-s { --v: no; }
  @supports (width: stretch) { .at-s { --v: yes; } }
  .at-w { --v: no; }
  @supports (width: -webkit-fill-available) { .at-w { --v: yes; } }
  .at-m { --v: no; }
  @supports (width: -moz-available) { .at-m { --v: yes; } }
</style>
<body>
<div id="stage"></div>
<div id="at-s" class="at-s"></div>
<div id="at-w" class="at-w"></div>
<div id="at-m" class="at-m"></div>
<script>
var stage = document.getElementById('stage');
var failed = 0;
function checkEq(label, got, want) {
  if (got === want) {
    console.log('PASS ' + label);
  } else {
    console.log('FAIL ' + label + ': got ' + got + ', want ' + want);
    failed++;
  }
}
function checkBox(label, html, wantW, wantH, wantCsw, wantCsh) {
  stage.innerHTML = html;
  var el = document.getElementById('t');
  var r = el.getBoundingClientRect();
  var cs = getComputedStyle(el);
  var ok = (wantW === null || Math.abs(r.width - wantW) <= 1.0) &&
           (wantH === null || Math.abs(r.height - wantH) <= 1.0);
  if (wantCsw !== undefined && cs.width !== wantCsw) ok = false;
  if (wantCsh !== undefined && cs.height !== wantCsh) ok = false;
  if (ok) {
    console.log('PASS ' + label);
  } else {
    console.log('FAIL ' + label + ': got (' + r.width.toFixed(2) + ',' + r.height.toFixed(2) +
      ' cs=' + cs.width + ',' + cs.height + '), want (' + wantW + ',' + wantH + ')');
    failed++;
  }
}

stage.innerHTML = '<div id="b" style="display:inline-block">a</div>';
var chW = document.getElementById('b').getBoundingClientRect().width;
var vw = window.innerWidth;
var vh = window.innerHeight;

/* 1. Parsing, CSS.supports, @supports, getComputedStyle */
checkEq('sup/width-stretch', CSS.supports('width', 'stretch'), true);
checkEq('sup/height-webkit', CSS.supports('height', '-webkit-fill-available'), true);
checkEq('sup/inline-size-stretch', CSS.supports('inline-size', 'stretch'), true);
checkEq('sup/logical-width-stretch', CSS.supports('-webkit-logical-width', 'stretch'), true);
checkEq('sup/flex-basis-stretch', CSS.supports('flex-basis', 'stretch'), true);
checkEq('sup/flex-stretch', CSS.supports('flex', 'stretch'), true);
checkEq('sup/flex-basis-webkit-reject', CSS.supports('flex-basis', '-webkit-fill-available'), false);
checkEq('sup/moz-reject', CSS.supports('width', '-moz-available'), false);
checkEq('sup/margin-stretch-reject', CSS.supports('margin-left', 'stretch'), false);
checkEq('sup/margin-fit-reject', CSS.supports('margin-left', 'fit-content'), false);
checkEq('sup/padding-min-reject', CSS.supports('padding-left', 'min-content'), false);
checkEq('sup/top-max-reject', CSS.supports('top', 'max-content'), false);
checkEq('sup/line-height-stretch-reject', CSS.supports('line-height', 'stretch'), false);
checkEq('at-supports/stretch', getComputedStyle(document.getElementById('at-s')).getPropertyValue('--v').trim(), 'yes');
checkEq('at-supports/webkit', getComputedStyle(document.getElementById('at-w')).getPropertyValue('--v').trim(), 'yes');
checkEq('at-supports/moz', getComputedStyle(document.getElementById('at-m')).getPropertyValue('--v').trim(), 'no');

stage.innerHTML = '<div id="h" style="display:none;width:-webkit-fill-available;min-width:stretch;flex-basis:stretch">a</div>';
var csH = getComputedStyle(document.getElementById('h'));
checkEq('computed/webkit-as-stretch', csH.width, 'stretch');
checkEq('computed/min-width-stretch', csH.minWidth, 'stretch');
checkEq('computed/flex-basis-stretch', csH.flexBasis, 'stretch');

/* 2. Fallbacks & layout contexts */
checkBox('fb/50-then-stretch', '<div class="p300"><div id="t" style="display:inline-block;width:50%;width:stretch">a</div></div>', 300, 20);
checkBox('fb/50-then-moz', '<div class="p300"><div id="t" style="display:inline-block;width:50%;width:-moz-available">a</div></div>', 150, 20);
checkBox('block/h-stretch', '<div class="p300"><div id="t" style="height:stretch">a</div></div>', 300, 200);
checkBox('block/h-stretch-indef', '<div style="width:300px"><div id="t" style="height:stretch">a</div></div>', 300, 20);
checkBox('ib/w-stretch-def', '<div class="p300"><div id="t" style="display:inline-block;width:stretch">a</div></div>', 300, 20);
checkBox('ib/w-stretch-indef', '<div class="pindef"><div id="t" style="display:inline-block;width:stretch">a</div></div>', chW, 20);
checkBox('float/w-stretch', '<div class="p300"><div id="t" style="float:left;width:stretch">a</div></div>', 300, 20);
checkBox('flex-row/fb-stretch', '<div class="p300" style="display:flex;align-items:flex-start"><div id="t" style="flex-basis:stretch">a</div></div>', 300, 20);
checkBox('flex-row/h-stretch-start', '<div class="p300" style="display:flex;align-items:flex-start"><div id="t" style="height:stretch">a</div></div>', chW, 200);
checkBox('flex-row/h-stretch-minh', '<div style="width:300px;min-height:150px;display:flex;align-items:center"><div id="t" style="height:stretch">a</div></div>', chW, 150);
checkBox('flex-row/h-stretch-auto', '<div style="width:300px;display:flex;align-items:center"><div id="t" style="height:stretch">a</div><div style="height:90px">b</div></div>', chW, 90);
checkBox('flex-row/min-h-stretch-auto', '<div style="width:300px;display:flex;align-items:center"><div id="t" style="min-height:stretch">a</div><div style="height:90px">b</div></div>', chW, 90);
checkBox('flex-row/wrap-h-stretch-margin', '<div style="width:300px;display:flex;flex-wrap:wrap;align-items:start"><div style="height:90px;width:200px">b</div><div style="height:40px;width:200px">b</div><div id="t" style="height:stretch;margin:5px">a</div></div>', chW, 30);
checkBox('flex-col/w-stretch-start', '<div class="p300" style="display:flex;flex-direction:column;align-items:flex-start"><div id="t" style="width:stretch">a</div></div>', 300, 20);
checkBox('flex-col/fb-stretch', '<div class="p300" style="display:flex;flex-direction:column;align-items:flex-start"><div id="t" style="flex-basis:stretch">a</div></div>', chW, 200);
checkBox('grid/wh-stretch-start', '<div class="p300" style="display:grid;grid-template-columns:300px;grid-template-rows:200px;justify-items:start;align-items:start"><div id="t" style="width:stretch;height:stretch">a</div></div>', 300, 200);
checkBox('grid/max-content-min-h-stretch', '<div class="p300" style="display:grid;grid-template-rows:1fr;align-items:start"><div id="t" style="height:max-content;min-height:stretch">a</div></div>', 300, 200);
checkBox('abs/no-inset', '<div class="p300"><div id="t" style="position:absolute;width:stretch;height:stretch">a</div></div>', 300, 200);
checkBox('abs/auto-static-pad', '<div class="p300" style="padding:7px"><div id="t" style="position:absolute;width:stretch;height:stretch">a</div></div>', 307, 207);
checkBox('abs/auto-static-rtl', '<div class="p300" style="padding:7px;direction:rtl"><div id="t" style="position:absolute;width:stretch;top:0">a</div></div>', 307, 20);
checkBox('abs/auto-static-minmax', '<div class="p300" style="padding:7px"><div id="t" style="position:absolute;min-width:stretch;min-height:stretch">a</div></div>', 307, 207);
checkBox('abs/auto-static-y-offset', '<div class="p300" style="padding:7px"><p style="margin:0;height:30px"></p><div id="t" style="position:absolute;height:stretch;left:0">a</div></div>', chW, 177);
checkBox('abs/auto-static-flex', '<div class="p300" style="padding:7px;display:flex;justify-content:center;align-items:center"><div id="t" style="position:absolute;width:stretch;height:stretch">a</div></div>', 314, 214);
checkBox('abs/insets', '<div class="p300"><div id="t" style="position:absolute;left:20px;right:30px;top:10px;bottom:20px;width:stretch;height:stretch">a</div></div>', 250, 170);
checkBox('fixed/insets', '<div id="t" style="position:fixed;left:20px;right:30px;top:10px;bottom:20px;width:stretch;height:stretch">a</div>', vw - 50, vh - 30);
checkBox('table/wh-stretch', '<div class="p300"><table id="t" style="width:stretch;height:stretch;border-collapse:collapse"><tr><td style="padding:0">a</td></tr></table></div>', 300, 200);
checkBox('canvas/w-stretch', '<div class="p300"><canvas id="t" width="40" height="20" style="display:block;width:stretch"></canvas></div>', 300, 150);
checkBox('canvas/h-stretch', '<div class="p300"><canvas id="t" width="40" height="20" style="display:block;height:stretch"></canvas></div>', 400, 200);
checkBox('multicol/wh-stretch', '<div style="width:320px;height:200px;column-count:2;column-gap:20px"><div id="t" style="display:inline-block;width:stretch;height:stretch">a</div></div>', 150, 20);
checkBox('vrl/logical-stretch', '<div class="p300" style="writing-mode:vertical-rl"><div id="t" style="display:inline-block;inline-size:stretch;block-size:stretch">a</div></div>', 300, 200);

/* 3. Box model, non-BFC vertical margins, min/max, aspect-ratio */
checkBox('bm/content-box', '<div class="p300"><div id="t" style="display:inline-block;width:stretch;margin:0 20px;border:5px solid;padding:10px;box-sizing:content-box">a</div></div>', 260, 50, '230px', '20px');
checkBox('bm/border-box', '<div class="p300"><div id="t" style="display:inline-block;width:stretch;margin:0 20px;border:5px solid;padding:10px;box-sizing:border-box">a</div></div>', 260, 50, '260px', '50px');
checkBox('bm/bfc-vertical-margin', '<div class="p300"><div id="t" style="height:stretch;margin:10px 0;border:5px solid;padding:10px;box-sizing:content-box">a</div></div>', 300, 180, '270px', '150px');
checkBox('bm/nonbfc-vertical-margin', '<div style="width:300px;height:200px"><div id="t" style="height:stretch;margin:10px 0;border:5px solid;padding:10px;box-sizing:content-box">a</div></div>', 300, 200, '270px', '170px');
checkBox('minmax/min-w-stretch', '<div class="p300"><div id="t" style="display:inline-block;width:50px;min-width:stretch">a</div></div>', 300, 20);
checkBox('minmax/max-w-stretch', '<div class="p300"><div id="t" style="display:inline-block;width:500px;max-width:stretch">a</div></div>', 300, 20);
checkBox('minmax/indef-min-max', '<div class="pindef"><div id="t" style="display:inline-block;width:50px;min-width:stretch;max-width:stretch">a</div></div>', 50, 20);
checkBox('ratio/h-stretch-w-auto', '<div class="p300"><div id="t" style="display:inline-block;height:stretch;aspect-ratio:2/1">a</div></div>', 400, 200);
checkBox('nest/flex-grid-stretch', '<div class="p300" style="display:flex"><div style="display:grid;width:stretch;height:stretch;grid-template-columns:1fr;grid-template-rows:1fr;justify-items:start;align-items:start"><div id="t" style="width:stretch;height:stretch;margin:10px">a</div></div></div>', 280, 180);

/* 4. Dynamic add/remove and parent resize relayout */
stage.innerHTML = '<div id="p" style="display:flow-root;width:300px;height:200px"><div id="t" style="display:inline-block">a</div></div>';
var p = document.getElementById('p');
var el = document.getElementById('t');
var r0 = el.getBoundingClientRect();
el.style.width = 'stretch';
el.style.height = 'stretch';
var r1 = el.getBoundingClientRect();
p.style.width = '400px';
p.style.height = '260px';
var r2 = el.getBoundingClientRect();
el.style.width = '';
el.style.height = '';
var r3 = el.getBoundingClientRect();
checkEq('dyn/added', Math.round(r1.width) + 'x' + Math.round(r1.height), '300x200');
checkEq('dyn/parent-resize', Math.round(r2.width) + 'x' + Math.round(r2.height), '400x260');
checkEq('dyn/removed-reverts', Math.abs(r3.width - r0.width) < 0.5 && Math.abs(r3.height - r0.height) < 0.5, true);

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL (' + failed + ')'));
</script>
</body>
HTML

for mode in single threads; do
	if [ "$mode" = "threads" ]; then
		timeout 60 "$browser" --threads --run --settle-ms=300 --width=800 --height=600 "$work/test.html" > "$work/test-$mode.out" 2>&1
	else
		timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/test.html" > "$work/test-$mode.out" 2>&1
	fi
	if ! grep -q '^DONE PASS$' "$work/test-$mode.out"; then
		echo "=== $mode FAIL ==="
		grep -E '^(FAIL|DONE) ' "$work/test-$mode.out"
		echo "$name: FAIL ($mode)"
		exit 1
	fi
done
echo "$name: PASS"
exit 0
