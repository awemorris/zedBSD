#!/bin/sh
# Checks that when a grid container is sized under a min-content constraint,
# scroll-container items (overflow: auto or hidden) in auto/1fr/minmax(auto,..)
# tracks contribute their automatic minimum (0 plus border/padding/min-width),
# while min-content tracks, overflow: clip/visible, and max-/fit-content remain
# unchanged (CSS Grid 1 sections 6.6 & 12.5).
# Last line: browser-grid-min-content-scroll-item-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-grid-min-content-scroll-item-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-grid-min-content-scroll-item}
name=browser-grid-min-content-scroll-item-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>grid min-content scroll container item contribution</title>
<body style="margin:0"><div id=w></div>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got "' + got + '" want "' + want + '"');
		failed = 1;
	}
}
var w = document.getElementById('w');
function G(label, wd, cols, item, want) {
	w.innerHTML = '<div style="display:grid;width:' + wd + (cols ? ';grid-template-columns:' + cols : '') + '"><div style="' + item + '"><div style="width:80px;height:10px"></div></div></div>';
	var g = w.firstChild;
	var got = g.offsetWidth + ' ' + getComputedStyle(g).gridTemplateColumns + ' ' + g.firstChild.offsetWidth;
	check(label, got, want);
}
var a = 'overflow:auto';
G('auto', 'min-content', '', a, '0 0px 0');
G('hidden', 'min-content', '', 'overflow:hidden', '0 0px 0');
G('clip', 'min-content', '', 'overflow:clip', '80 80px 80');
G('visible', 'min-content', '', '', '80 80px 80');
G('pad', 'min-content', '', a + ';padding:5px;border:1px solid', '12 12px 12');
G('minw', 'min-content', '', a + ';min-width:30px', '30 30px 30');
G('width', 'min-content', '', a + ';width:40px', '40 40px 40');
G('explicit', 'min-content', 'auto', a, '0 0px 0');
G('two', 'min-content', 'auto auto', a, '0 0px 0px 0');
G('mincol', 'min-content', 'min-content', a, '80 80px 80');
G('minmax', 'min-content', 'minmax(auto,60px)', a, '0 0px 0');
G('minmaxmin', 'min-content', 'minmax(min-content,1fr)', a, '80 80px 80');
G('fr', 'min-content', '1fr', a, '0 0px 0');
G('max', 'max-content', '', a, '80 80px 80');
G('fit', 'fit-content', '', a, '80 80px 80');
G('300', '300px', '', a, '300 300px 300');

w.innerHTML = '<div style="float:left;width:min-content"><div style="display:grid"><div style="overflow:auto"><div style="width:80px;height:10px"></div></div><div style="width:20px"></div></div></div>';
check('inner', String(w.firstChild.offsetWidth), '20');
console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=600 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
