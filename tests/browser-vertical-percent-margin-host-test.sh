#!/bin/sh
# Checks percentage margins on vertical-writing-mode children (resolved against
# the containing block's inline-axis size, not the child's) in block, flex, and
# grid containers, plus vertical margin:auto centering in grid.
# Last line: browser-vertical-percent-margin-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-vertical-percent-margin-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-vertical-percent-margin}
[ -x "$browser" ] || { echo "browser-vertical-percent-margin-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>vertical-percent-margin</title>
<style>
@font-face{font-family:M;src:url(/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf)}
body{margin:0;font:16px/20px M}
.c{position:relative;margin-bottom:10px}
</style>
<div class="c" id="c1" style="width:300px;height:200px"><div id="b1" style="writing-mode:vertical-rl;margin:10%;width:20px;height:10px"></div></div>
<div class="c" id="c2" style="display:flex;width:300px;height:100px"><div id="f1" style="writing-mode:vertical-rl;margin:10%">ab</div></div>
<div class="c" id="c3" style="display:grid;width:300px;height:100px"><div id="g1" style="writing-mode:vertical-rl;margin:10%">ab</div></div>
<div class="c" id="c4" style="display:grid;width:300px;height:100px"><div id="g2" style="writing-mode:vertical-rl;margin:auto">ab</div></div>
<div class="c" id="c5" style="writing-mode:vertical-rl;width:300px;height:200px"><div id="vp" style="writing-mode:horizontal-tb;margin:10%;width:20px;height:10px"></div></div>
<div class="c" id="c6" style="width:300px;height:200px"><div id="dyn" style="writing-mode:vertical-rl;margin:10%;width:20px;height:10px"></div></div>
<div class="c" id="c7" style="writing-mode:vertical-rl;width:300px;height:100px"><div id="av" style="position:absolute;writing-mode:vertical-lr;margin:0 10%;right:0;width:20px;height:10px"></div></div>
<script>
function r1(x) { return Math.round(x * 10) / 10; }
function box(cid, id) {
	var p = document.getElementById(cid).getBoundingClientRect();
	var r = document.getElementById(id).getBoundingClientRect();
	return r1(r.x - p.x) + ',' + r1(r.y - p.y) + ',' + r1(r.width) + ',' + r1(r.height);
}
document.fonts.load('16px M').then(function () {
	setTimeout(function () {
		console.log('VM b1 ' + box('c1','b1'));
		console.log('VM f1 ' + box('c2','f1'));
		console.log('VM g1 ' + box('c3','g1'));
		console.log('VM g2 ' + box('c4','g2'));
		console.log('VM vp ' + box('c5','vp'));
		console.log('VM av ' + box('c7','av'));
		console.log('VM dyn_before ' + box('c6','dyn'));
		document.getElementById('c6').style.width = '400px';
		console.log('VM dyn_after ' + box('c6','dyn'));
	}, 100);
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=500 --width=500 --height=900 "$work/page.html" > "$work/out" 2>&1
grep -o 'VM .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
VM b1 30,0,20,10
VM f1 30,30,20,40
VM g1 30,30,240,40
VM g2 140,40.4,20,19.3
VM vp 260,20,20,10
VM av 270,0,20,10
VM dyn_before 30,0,20,10
VM dyn_after 40,0,20,10
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-vertical-percent-margin-host-test: PASS"
	exit 0
fi
echo "browser-vertical-percent-margin-host-test: FAIL"
exit 1
