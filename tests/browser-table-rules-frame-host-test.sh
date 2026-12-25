#!/bin/sh
# Checks legacy HTML table rules and frame presentational hints (HTML Living
# Standard section 15.3.9), collapsed table inset->ridge and outset->groove
# rendering (CSS 2.2 section 17.6.2), and post-render dynamic rules/frame
# updates propagating to cells.
# Last line: browser-table-rules-frame-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-table-rules-frame-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-table-rules-frame}
name=browser-table-rules-frame-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/static.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>table rules frame</title>
<style>*{font:16px/20px monospace}body{width:900px;margin:0}</style>
<body><div id="w"></div>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + got + ', want ' + want);
		failed = 1;
	}
}
function describe(html) {
	w.innerHTML = html;
	var out = [];
	w.querySelectorAll('table,tbody,td').forEach(function(e) {
		var c = getComputedStyle(e);
		out.push(e.tagName + ':' + c.borderWidth + '/' + c.borderStyle + '/' + c.borderColor + '/' + c.borderCollapse);
	});
	return out.join(' ; ');
}

check('rules-none',
	describe('<table rules="none"><tr><td>x</td></tr></table>'),
	'TABLE:0px/hidden/rgb(0, 0, 0)/collapse ; TBODY:0px/none/rgb(0, 0, 0)/collapse ; TD:0px/none/rgb(0, 0, 0)/collapse');
check('rules-none-border-2',
	describe('<table border="2" rules="none"><tr><td>x</td></tr></table>'),
	'TABLE:2px/outset/rgb(0, 0, 0)/collapse ; TBODY:0px/none/rgb(0, 0, 0)/collapse ; TD:0px/none/rgb(0, 0, 0)/collapse');
check('rules-groups',
	describe('<table rules="groups"><tr><td>x</td></tr></table>'),
	'TABLE:0px/hidden/rgb(0, 0, 0)/collapse ; TBODY:1px 0px/solid none/rgb(0, 0, 0)/collapse ; TD:0px/none/rgb(0, 0, 0)/collapse');
check('rules-rows',
	describe('<table rules="rows"><tr><td>x</td></tr></table>'),
	'TABLE:0px/hidden/rgb(0, 0, 0)/collapse ; TBODY:0px/none/rgb(0, 0, 0)/collapse ; TD:1px 0px/solid none/rgb(0, 0, 0)/collapse');
check('rules-cols',
	describe('<table rules="cols"><tr><td>x</td></tr></table>'),
	'TABLE:0px/hidden/rgb(0, 0, 0)/collapse ; TBODY:0px/none/rgb(0, 0, 0)/collapse ; TD:0px 1px/none solid/rgb(0, 0, 0)/collapse');
check('rules-ALL',
	describe('<table rules="ALL"><tr><td>x</td></tr></table>'),
	'TABLE:0px/hidden/rgb(0, 0, 0)/collapse ; TBODY:0px/none/rgb(0, 0, 0)/collapse ; TD:1px/solid/rgb(0, 0, 0)/collapse');
check('rules-invalid',
	describe('<table rules="x"><tr><td>x</td></tr></table>'),
	'TABLE:0px/none/rgb(0, 0, 0)/separate ; TBODY:0px/none/rgb(0, 0, 0)/separate ; TD:0px/none/rgb(0, 0, 0)/separate');

check('frame-void-border-2',
	describe('<table border="2" frame="void"><tr><td>x</td></tr></table>'),
	'TABLE:0px/hidden/rgb(0, 0, 0)/separate ; TBODY:0px/none/rgb(0, 0, 0)/separate ; TD:1px/inset/rgb(0, 0, 0)/separate');
check('frame-above',
	describe('<table frame="above"><tr><td>x</td></tr></table>'),
	'TABLE:1px 0px 0px/solid hidden hidden/rgb(0, 0, 0)/separate ; TBODY:0px/none/rgb(0, 0, 0)/separate ; TD:0px/none/rgb(0, 0, 0)/separate');
check('frame-hsides',
	describe('<table frame="hsides"><tr><td>x</td></tr></table>'),
	'TABLE:1px 0px/solid hidden/rgb(0, 0, 0)/separate ; TBODY:0px/none/rgb(0, 0, 0)/separate ; TD:0px/none/rgb(0, 0, 0)/separate');
check('frame-vsides',
	describe('<table frame="vsides"><tr><td>x</td></tr></table>'),
	'TABLE:0px 1px/hidden solid/rgb(0, 0, 0)/separate ; TBODY:0px/none/rgb(0, 0, 0)/separate ; TD:0px/none/rgb(0, 0, 0)/separate');
check('frame-BOX-border-2',
	describe('<table border="2" frame="BOX"><tr><td>x</td></tr></table>'),
	'TABLE:1px/solid/rgb(0, 0, 0)/separate ; TBODY:0px/none/rgb(0, 0, 0)/separate ; TD:1px/inset/rgb(0, 0, 0)/separate');

check('rules-all-frame-hsides',
	describe('<table rules="all" frame="hsides"><tr><td>x</td></tr></table>'),
	'TABLE:1px 0px/solid hidden/rgb(0, 0, 0)/collapse ; TBODY:0px/none/rgb(0, 0, 0)/collapse ; TD:1px/solid/rgb(0, 0, 0)/collapse');
check('border-rules-frame-color',
	describe('<table border="1" rules="rows" frame="void" bordercolor="red"><tr><td>x</td></tr></table>'),
	'TABLE:0px/hidden/rgb(255, 0, 0)/collapse ; TBODY:0px/none/rgb(255, 0, 0)/collapse ; TD:1px 0px/solid none/rgb(255, 0, 0)/collapse');

/* Plain table without rules/frame stays unchanged. */
check('plain-table',
	describe('<table><tr><td>x</td></tr></table>'),
	'TABLE:0px/none/rgb(0, 0, 0)/separate ; TBODY:0px/none/rgb(0, 0, 0)/separate ; TD:0px/none/rgb(0, 0, 0)/separate');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

cat > "$work/collapse-paint.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>collapse inset outset</title>
<style>
body { margin: 0; background: white; }
table { width: 100px; border-collapse: collapse; margin: 0 0 4px 0; box-sizing: border-box; height: 12px; }
td { padding: 0; height: 12px; box-sizing: border-box; }
</style>
<body>
<table style="border:6px inset red"><tr><td></td></tr></table>
<table style="border:6px outset red"><tr><td></td></tr></table>
</body>
HTML

cat > "$work/dynamic.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>table rules dynamic</title>
<body>
<table id="t"><tr><td id="c">x</td></tr></table>
<script>
requestAnimationFrame(function() {
	requestAnimationFrame(function() {
		document.getElementById('t').setAttribute('rules', 'all');
		requestAnimationFrame(function() {
			var ct = getComputedStyle(document.getElementById('t'));
			var cc = getComputedStyle(document.getElementById('c'));
			var got = ct.borderCollapse + '/' + ct.borderStyle + ' ' + cc.borderWidth + '/' + cc.borderStyle;
			if (got === 'collapse/hidden 1px/solid') {
				console.log('PASS dynamic-table-rules');
				console.log('DONE PASS');
			} else {
				console.log('FAIL dynamic-table-rules: got ' + got + ', want collapse/hidden 1px/solid');
				console.log('DONE FAIL');
			}
		});
	});
});
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=900 --height=400 "$work/static.html" > "$work/static.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/static.out"
if ! grep -q '^DONE PASS$' "$work/static.out"; then
	echo "$name: FAIL"
	exit 1
fi

timeout 60 "$browser" --render --output="$work/collapse.ppm" --width=120 --height=60 --settle-ms=300 "$work/collapse-paint.html" > "$work/collapse.out" 2>&1
/usr/bin/python3 - "$work/collapse.ppm" <<'PY' || { echo "$name: FAIL"; exit 1; }
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
# Table 0 (y=0..17): inset -> ridge (top outer light FF0000 at y=1, inner dark AB0000 at y=4)
# Table 1 (y=22..39): outset -> groove (top outer dark AB0000 at y=23, inner light FF0000 at y=26)
t0_out = im.getpixel((50, 1))
t0_in = im.getpixel((50, 4))
t1_out = im.getpixel((50, 23))
t1_in = im.getpixel((50, 26))
ok = True
if t0_out == (255, 0, 0) and t0_in == (171, 0, 0):
    print("PASS collapse-inset-as-ridge")
else:
    print("FAIL collapse-inset-as-ridge:", t0_out, t0_in)
    ok = False
if t1_out == (171, 0, 0) and t1_in == (255, 0, 0):
    print("PASS collapse-outset-as-groove")
else:
    print("FAIL collapse-outset-as-groove:", t1_out, t1_in)
    ok = False
sys.exit(0 if ok else 1)
PY

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=200 "$work/dynamic.html" > "$work/dynamic.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/dynamic.out"
if ! grep -q '^DONE PASS$' "$work/dynamic.out"; then
	echo "$name: FAIL"
	exit 1
fi

echo "$name: PASS"
exit 0
