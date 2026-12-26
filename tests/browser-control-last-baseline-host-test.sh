#!/bin/sh
# Checks last-baseline alignment for <textarea> (last line of content, clamped
# to border box when overflowing) and list-box <select> (last option baseline)
# in flex and grid, plus first-baseline / empty controls and dynamic mutation.
# Last line: browser-control-last-baseline-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-control-last-baseline-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-control-last-baseline}
[ -x "$browser" ] || { echo "browser-control-last-baseline-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>control-last-baseline</title>
<style>
@font-face{font-family:M;src:url(/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf)}
body{margin:0;font:16px/20px M}
.c{margin-bottom:10px}
</style>
<div class="c" id="c1" style="display:flex;align-items:last baseline;font:16px/20px M"><textarea id="f_t1" rows=2 cols=5 style="font:inherit">a
b</textarea><span id="f_s1">x</span><textarea id="f_t2" rows=3 cols=5 style="font:inherit">a</textarea><select id="f_sel" size=3 style="font:inherit"><option>1</select></div>
<div class="c" id="c2" style="display:grid;grid-auto-flow:column;align-items:last baseline;justify-content:start;font:16px/20px M"><textarea id="g_t1" rows=2 cols=5 style="font:inherit">a
b</textarea><span id="g_s1">x</span><textarea id="g_t2" rows=3 cols=5 style="font:inherit">a</textarea><select id="g_sel" size=3 style="font:inherit"><option>1</select></div>
<div class="c" id="c3" style="display:flex;align-items:last baseline;font:16px/20px M"><textarea id="sc_t" rows=2 cols=5 style="font:inherit">a
b
c
d</textarea><span id="sc_s">x</span></div>
<div class="c" id="c4" style="display:flex;align-items:baseline;font:16px/20px M"><textarea id="fb_t" rows=2 cols=5 style="font:inherit">a
b</textarea><span id="fb_s">x</span></div>
<div class="c" id="c5" style="display:flex;align-items:last baseline;font:16px/20px M"><textarea id="em_t" rows=2 cols=5 style="font:inherit"></textarea><span id="em_s">x</span></div>
<div class="c" id="cd" style="display:flex;align-items:last baseline;font:16px/20px M"><textarea id="dy_t" rows=2 cols=5 style="font:inherit">a</textarea><span id="dy_s">x</span></div>
<script>
function y(cid, id) { return Math.round(document.getElementById(id).getBoundingClientRect().y - document.getElementById(cid).getBoundingClientRect().y); }
function h(id) { return Math.round(document.getElementById(id).getBoundingClientRect().height); }
document.fonts.load('16px M').then(function () {
	setTimeout(function () {
		console.log('BL flex ' + h('c1') + ' ' + y('c1','f_t1') + ' ' + y('c1','f_s1') + ' ' + y('c1','f_t2') + ' ' + y('c1','f_sel'));
		console.log('BL grid ' + h('c2') + ' ' + y('c2','g_t1') + ' ' + y('c2','g_s1') + ' ' + y('c2','g_t2') + ' ' + y('c2','g_sel'));
		console.log('BL scroll ' + h('c3') + ' ' + y('c3','sc_t') + ' ' + y('c3','sc_s'));
		console.log('BL first ' + y('c4','fb_t') + ' ' + y('c4','fb_s'));
		console.log('BL empty ' + y('c5','em_t') + ' ' + y('c5','em_s'));
		console.log('BL dyn_before ' + y('cd','dy_t') + ' ' + y('cd','dy_s'));
		document.getElementById('dy_t').value = 'a\nb';
		console.log('BL dyn_after ' + y('cd','dy_t') + ' ' + y('cd','dy_s'));
	}, 100);
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=500 --width=600 --height=900 "$work/page.html" > "$work/out" 2>&1
grep -o 'BL .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
BL flex 86 0 23 20 22
BL grid 86 0 23 20 22
BL scroll 51 0 31
BL first 0 3
BL empty 0 3
BL dyn_before 0 3
BL dyn_after 0 23
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-control-last-baseline-host-test: PASS"
	exit 0
fi
echo "browser-control-last-baseline-host-test: FAIL"
exit 1
