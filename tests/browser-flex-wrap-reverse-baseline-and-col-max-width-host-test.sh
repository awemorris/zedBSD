#!/bin/sh
# Checks flex-wrap: wrap-reverse first/last baseline alignment (swapped cross
# edges) and column wrap cross-axis percentage max-width clamping, plus wrap /
# row-reverse controls and post-render dynamic mutation.
# Last line: browser-flex-wrap-reverse-baseline-and-col-max-width-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-flex-wrap-reverse-baseline-and-col-max-width-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-flex-wrap-reverse-baseline-and-col-max-width}
[ -x "$browser" ] || { echo "browser-flex-wrap-reverse-baseline-and-col-max-width-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>flex-wr-baseline</title>
<style>
@font-face{font-family:M;src:url(/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf)}
body{margin:0;font:16px/20px M}
.c{margin-bottom:10px}
</style>
<div class="c" id="c1" style="display:flex;flex-flow:row wrap-reverse;align-items:baseline;width:60px;height:120px"><div id="a1" style="font-size:30px;line-height:40px">a</div><div id="b1">b</div><div id="s1" style="align-self:stretch">c</div><div id="d1" style="padding-top:9px">d</div><div id="e1">e</div></div>
<div class="c" id="c2" style="display:flex;flex-flow:row wrap-reverse;align-items:last baseline;width:60px;height:120px"><div id="a2" style="font-size:30px;line-height:40px">a</div><div id="b2">b</div><div id="s2" style="align-self:stretch">c</div><div id="d2" style="padding-top:9px">d</div><div id="e2">e</div></div>
<div class="c" id="c3" style="display:flex;flex-flow:column wrap;width:200px;height:100px"><div id="m1" style="max-width:10%">aa</div><div id="m2">bb</div></div>
<div class="c" id="c4" style="display:flex;flex-flow:row wrap;align-items:baseline;width:60px;height:120px"><div id="a4" style="font-size:30px;line-height:40px">a</div><div id="b4">b</div><div id="d4" style="padding-top:9px">d</div></div>
<div class="c" id="c5" style="display:flex;flex-flow:row-reverse wrap;align-items:baseline;width:60px;height:120px"><div id="a5" style="font-size:30px;line-height:40px">a</div><div id="b5">b</div></div>
<div class="c" id="cd" style="display:flex;flex-flow:row wrap;align-items:baseline;width:60px;height:120px"><div id="ad" style="font-size:30px;line-height:40px">a</div><div id="bd">b</div></div>
<script>
function y(cid, id) { return Math.round(document.getElementById(id).getBoundingClientRect().y - document.getElementById(cid).getBoundingClientRect().y); }
function w(id) { return Math.round(document.getElementById(id).getBoundingClientRect().width); }
document.fonts.load('16px M').then(function () {
	setTimeout(function () {
		console.log('FLX wr_base ' + y('c1','a1') + ' ' + y('c1','b1') + ' ' + y('c1','s1') + ' ' + y('c1','d1') + ' ' + y('c1','e1'));
		console.log('FLX wr_last ' + y('c2','a2') + ' ' + y('c2','b2') + ' ' + y('c2','s2') + ' ' + y('c2','d2') + ' ' + y('c2','e2'));
		console.log('FLX col_mw ' + w('m1') + ' ' + w('m2'));
		console.log('FLX ctrl_w ' + y('c4','a4') + ' ' + y('c4','b4') + ' ' + y('c4','d4'));
		console.log('FLX ctrl_rr ' + y('c5','a5') + ' ' + y('c5','b5'));
		console.log('FLX dyn_before ' + y('cd','ad') + ' ' + y('cd','bd'));
		document.getElementById('cd').style.flexWrap = 'wrap-reverse';
		console.log('FLX dyn_after ' + y('cd','ad') + ' ' + y('cd','bd'));
	}, 100);
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=500 --width=400 --height=900 "$work/page.html" > "$work/out" 2>&1
grep -o 'FLX .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
FLX wr_base 80 95 0 86 95
FLX wr_last 0 15 0 6 15
FLX col_mw 20 200
FLX ctrl_w 0 15 6
FLX ctrl_rr 0 15
FLX dyn_before 0 15
FLX dyn_after 80 95
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-flex-wrap-reverse-baseline-and-col-max-width-host-test: PASS"
	exit 0
fi
echo "browser-flex-wrap-reverse-baseline-and-col-max-width-host-test: FAIL"
exit 1
