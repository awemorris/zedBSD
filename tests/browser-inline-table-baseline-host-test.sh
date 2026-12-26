#!/bin/sh
# Checks inline-table baseline alignment for bare-text anonymous cells,
# explicit baseline-aligned table cells, caption + middle-aligned <td>, and
# multi-row inline-tables (first row baseline), tables inside an inline-block
# (they give it no baseline), plus dynamic mutation.
# Last line: browser-inline-table-baseline-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-inline-table-baseline-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-inline-table-baseline}
[ -x "$browser" ] || { echo "browser-inline-table-baseline-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>inline-table-baseline</title>
<style>
@font-face{font-family:M;src:url(/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf)}
body{margin:0;font:16px/20px M}
</style>
<div id="da">x<span style="display:inline-table;border:5px solid;padding:5px"><span style="display:table-cell">X</span></span>y</div>
<div id="db">x<span style="display:inline-table;border:5px solid">X</span>y</div>
<div id="dc"><span id="xc">x</span><table style="display:inline-table;border:5px solid;border-spacing:3px"><tr><td>X<tr><td>Y</table>y</div>
<div id="dd">x<table style="display:inline-table"></table>y</div>
<div id="de">x<table style="display:inline-table"><caption>c</caption><tr><td>X</table>y</div>
<div id="dg"><span id="xg">x</span><table style="display:inline-table"><tr><td style="vertical-align:super">X<br>Y</table>y</div>
<div id="dh"><span id="xh">x</span><table style="display:inline-table"><tr><td style="vertical-align:5px">X<br>Y</table>y</div>
<div id="di"><span id="xi">x</span><table style="display:inline-table"><tr><td style="vertical-align:top">X<br>Y</table>y</div>
<div id="dj">x<div style="display:inline-block"><div style="display:table;height:50px">X</div></div>y</div>
<div id="dk">x<div style="display:inline-block">q<table><tr><td>X</table></div>y</div>
<div id="dl">x<div style="display:inline-flex"><div style="display:table;height:50px">X</div></div>y</div>
<div id="df">x<table style="display:inline-table"><caption>c</caption><tr><td id="dyn_td">X</table>y</div>
<script>
function h(id) { return Math.round(document.getElementById(id).getBoundingClientRect().height); }
function y(cid, id) { return Math.round(document.getElementById(id).getBoundingClientRect().y - document.getElementById(cid).getBoundingClientRect().y); }
document.fonts.load('16px M').then(function () {
	setTimeout(function () {
		console.log('IT a ' + h('da'));
		console.log('IT b ' + h('db'));
		console.log('IT c ' + h('dc') + ' ' + y('dc','xc'));
		console.log('IT d ' + h('dd'));
		console.log('IT e ' + h('de'));
		console.log('IT g ' + h('dg') + ' ' + y('dg','xg'));
		console.log('IT h ' + h('dh') + ' ' + y('dh','xh'));
		console.log('IT i ' + h('di') + ' ' + y('di','xi'));
		console.log('IT j ' + h('dj'));
		console.log('IT k ' + h('dk'));
		console.log('IT l ' + h('dl'));
		console.log('IT dyn_before ' + h('df'));
		document.getElementById('dyn_td').style.verticalAlign = 'baseline';
		console.log('IT dyn_after ' + h('df'));
	}, 100);
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=500 --width=400 --height=600 "$work/page.html" > "$work/out" 2>&1
grep -o 'IT .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
IT a 40
IT b 30
IT c 63 14
IT d 20
IT e 48
IT g 46 3
IT h 46 3
IT i 48 28
IT j 55
IT k 46
IT l 50
IT dyn_before 48
IT dyn_after 46
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-inline-table-baseline-host-test: PASS"
	exit 0
fi
echo "browser-inline-table-baseline-host-test: FAIL"
exit 1
