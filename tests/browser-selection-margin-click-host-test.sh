#!/bin/sh
# Checks caret placement when clicking or querying margins between stacked
# blocks, including nested margins, float/absolute siblings, display:none and
# zero-height children, textless children, RTL, and non-block containers.
# Last line: browser-selection-margin-click-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-selection-margin-click-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-selection-margin-click-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-selection-margin-click.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/basic.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>Margin click caret basic</title>
<style>
html, body { margin: 0; padding: 0; font-family: monospace; font-size: 16px; line-height: 20px; }
.wrap { overflow: hidden; }
.blk { width: 200px; margin: 40px 0 60px 100px; border: 10px solid #ccc; padding: 10px; box-sizing: content-box; }
#p2 { margin-top: 60px; margin-bottom: 0; }
</style>
<body>
<div id="wrap" class="wrap">
  <p id="p1" class="blk">First block text</p>
  <p id="p2" class="blk">Second block text</p>
</div>
<script>
function desc(n) {
	if (!n) return 'null';
	if (n.nodeType === 3) {
		var p = n.parentNode;
		return '#text(' + (p && p.id ? p.id : '') + ')';
	}
	return n.nodeName + (n.id ? '#' + n.id : '');
}
var clicks = [];
window.addEventListener('mouseup', function() {
	setTimeout(function() {
		var s = getSelection();
		clicks.push(desc(s.anchorNode) + '@' + s.anchorOffset);
		console.log('CLICK ' + clicks.length + ' ' + clicks[clicks.length - 1]);
	}, 0);
});
window.addEventListener('load', function() {
	var pts = [
		['pos-upper', 150, 110],
		['pos-left-upper', 50, 110],
		['pos-right-upper', 400, 110],
		['pos-mid', 150, 130],
		['pos-lower', 150, 150]
	];
	for (var i = 0; i < pts.length; i++) {
		var p = document.caretPositionFromPoint(pts[i][1], pts[i][2]);
		var r = document.caretRangeFromPoint(pts[i][1], pts[i][2]);
		console.log('API ' + pts[i][0] + ' pos=' + (p ? desc(p.offsetNode) + '@' + p.offset : 'null') +
		            ' rng=' + (r ? desc(r.startContainer) + '@' + r.startOffset : 'null'));
	}
});
</script>
</body>
HTML

cat > "$work/cases.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>Margin click caret cases</title>
<style>
html, body { margin: 0; padding: 0; font-family: monospace; font-size: 16px; line-height: 20px; }
p, div { margin: 0; padding: 0; }
</style>
<body>
<div id="stage"></div>
<script>
var failed = 0;
function desc(n) {
	if (!n) return 'null';
	if (n.nodeType === 3) {
		var p = n.parentNode;
		return '#text(' + (p && p.id ? p.id : '') + ')';
	}
	return n.nodeName + (n.id ? '#' + n.id : '');
}
function checkPoint(label, x, y, want) {
	var p = document.caretPositionFromPoint(x, y);
	var r = document.caretRangeFromPoint(x, y);
	var gotPos = p ? (desc(p.offsetNode) + '@' + p.offset) : 'null';
	var gotRng = r ? (desc(r.startContainer) + '@' + r.startOffset) : 'null';
	if (gotPos === want && gotRng === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': pos=' + gotPos + ' rng=' + gotRng + ' want=' + want);
		failed = 1;
	}
}
var stage = document.getElementById('stage');

/* 1. Float and position:absolute siblings inside a block stack. */
stage.innerHTML = '<div style="position:relative;overflow:hidden;padding:10px;width:500px;height:300px">' +
	'<div id="flt" style="float:right;width:120px;height:140px">Float box</div>' +
	'<div id="abs" style="position:absolute;left:350px;top:60px;width:120px;height:40px">Abs box</div>' +
	'<p id="p1" style="width:200px;margin:10px 0 60px 20px;border:5px solid #ccc">First flow</p>' +
	'<p id="p2" style="width:200px;margin:60px 0 0 20px;border:5px solid #ccc">Second flow</p>' +
	'</div>';
checkPoint('float-abs-upper', 100, 55, '#text(p2)@0');
checkPoint('float-abs-near-abs', 300, 55, '#text(p2)@0');

/* 2. display:none and zero-height children skipped. */
stage.innerHTML = '<div style="overflow:hidden">' +
	'<p id="p1" style="width:200px;margin:20px 0 30px 50px">First nz</p>' +
	'<div id="dnone" style="display:none">Hidden</div>' +
	'<div id="zero" style="height:0;overflow:hidden"></div>' +
	'<p id="p2" style="width:200px;margin:30px 0 0 50px">Second nz</p>' +
	'</div>';
checkPoint('none-zero-upper', 100, 50, '#text(p2)@0');

/* 3. Textless children (empty box and image-only box) keep a caret. */
var svg = "data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='60' height='30'><rect width='60' height='30' fill='green'/></svg>";
stage.innerHTML = '<div style="overflow:hidden">' +
	'<p id="p1" style="width:200px;margin:10px 0 40px 50px">Before empty</p>' +
	'<div id="empty" style="width:200px;height:20px;margin:40px 0 40px 50px;border:2px solid #999"></div>' +
	'<div id="imgbox" style="width:200px;margin:40px 0 40px 50px;border:2px solid #999"><img id="im" src="' + svg + '" width="60" height="30"></div>' +
	'<p id="p2" style="width:200px;margin:40px 0 0 50px">After img</p>' +
	'</div>';
checkPoint('textless-above-empty', 100, 40, 'DIV#empty@0');
checkPoint('textless-above-img', 100, 110, 'DIV#imgbox@0');
checkPoint('textless-below-img', 100, 185, '#text(p2)@0');

/* 4. Nested block margins. */
stage.innerHTML = '<div id="outer" style="overflow:hidden;padding:10px">' +
	'<div id="g1" style="overflow:hidden;margin-bottom:60px;border:2px solid #aaa">' +
		'<p id="a" style="width:200px;margin:10px 0 50px 40px">Nested A</p>' +
		'<p id="b" style="width:200px;margin:50px 0 10px 40px">Nested B</p>' +
	'</div>' +
	'<div id="g2" style="overflow:hidden;border:2px solid #aaa">' +
		'<p id="c" style="width:200px;margin:10px 0 10px 40px">Nested C</p>' +
	'</div></div>';
checkPoint('nested-inner-upper', 100, 55, '#text(b)@0');
checkPoint('nested-outer-upper', 100, 140, '#text(c)@0');

/* 5. RTL block stack. */
stage.innerHTML = '<div style="overflow:hidden;direction:rtl;width:400px">' +
	'<p id="p1" style="width:200px;margin:20px 50px 60px 0;border:5px solid #ccc">مرحبا واحد</p>' +
	'<p id="p2" style="width:200px;margin:60px 50px 0 0;border:5px solid #ccc">مرحبا اثنان</p>' +
	'</div>';
checkPoint('rtl-upper', 200, 65, '#text(p2)@0');

/* 6. Non-block containers keep nearest-line behavior. */
stage.innerHTML = '<div style="display:flex;flex-direction:column;gap:60px;padding:20px">' +
	'<div id="f1" style="width:200px;border:2px solid #ccc">Flex col 1</div>' +
	'<div id="f2" style="width:200px;border:2px solid #ccc">Flex col 2</div>' +
	'</div>';
checkPoint('flex-col-upper', 100, 55, '#text(f1)@10');
checkPoint('flex-col-lower', 100, 90, '#text(f2)@0');

stage.innerHTML = '<div style="display:grid;grid-template-columns:120px 120px;gap:60px 80px;padding:20px">' +
	'<div id="g1" style="border:2px solid #ccc">Grid 1</div>' +
	'<div id="g2" style="border:2px solid #ccc">Grid 2</div>' +
	'<div id="g3" style="border:2px solid #ccc">Grid 3</div>' +
	'<div id="g4" style="border:2px solid #ccc">Grid 4</div>' +
	'</div>';
checkPoint('grid-row-upper', 80, 55, '#text(g1)@6');

console.log(failed ? 'CASES_FAIL' : 'CASES_PASS');
</script>
</body>
HTML

pts="press@150:110,press@50:110,press@400:110,press@150:130,press@150:150,press@150:45,press@150:85,press@50:70,press@400:70,press@150:400"
"$browser" --run --key="$pts" "$work/basic.html" > "$work/basic.out" 2>&1
rc1=$?
"$browser" --run "$work/cases.html" > "$work/cases.out" 2>&1
rc2=$?

cat "$work/basic.out"
cat "$work/cases.out"

ok=1
[ "$rc1" -eq 0 ] || ok=0
[ "$rc2" -eq 0 ] || ok=0
grep -qx 'API pos-upper pos=#text(p2)@0 rng=#text(p2)@0' "$work/basic.out" || ok=0
grep -qx 'API pos-left-upper pos=#text(p2)@0 rng=#text(p2)@0' "$work/basic.out" || ok=0
grep -qx 'API pos-right-upper pos=#text(p2)@0 rng=#text(p2)@0' "$work/basic.out" || ok=0
grep -qx 'CLICK 1 #text(p2)@0' "$work/basic.out" || ok=0
grep -qx 'CLICK 2 #text(p2)@0' "$work/basic.out" || ok=0
grep -qx 'CLICK 3 #text(p2)@0' "$work/basic.out" || ok=0
grep -qx 'CLICK 4 #text(p2)@0' "$work/basic.out" || ok=0
grep -qx 'CLICK 5 #text(p2)@0' "$work/basic.out" || ok=0
grep -qx 'CLICK 6 #text(p1)@0' "$work/basic.out" || ok=0
grep -qx 'CLICK 7 #text(p1)@16' "$work/basic.out" || ok=0
grep -qx 'CLICK 8 #text(p1)@0' "$work/basic.out" || ok=0
grep -qx 'CLICK 9 #text(p1)@16' "$work/basic.out" || ok=0
grep -qx 'CLICK 10 #text(p2)@17' "$work/basic.out" || ok=0
grep -qx 'CASES_PASS' "$work/cases.out" || ok=0

if [ "$ok" -eq 1 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
