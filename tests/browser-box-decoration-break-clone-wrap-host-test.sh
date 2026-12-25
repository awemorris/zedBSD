#!/bin/sh
# Checks box-decoration-break: clone line wrapping: cloned opening edges count
# toward line width while cloned closing edges do not force premature wraps
# (they count where word-break: break-all cuts a word),
# leaving box-decoration-break: slice unchanged.
# Last line: browser-box-decoration-break-clone-wrap-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-box-decoration-break-clone-wrap-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-box-decoration-break-clone-wrap}
[ -x "$browser" ] || { echo "browser-box-decoration-break-clone-wrap-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>clone-wrap</title>
<style>
@font-face{font-family:M;src:url(/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf)}
body{margin:0;font:16px/20px M}
.cl{padding:0 10px;-webkit-box-decoration-break:clone;box-decoration-break:clone;border:1px solid}
.sl{padding:0 10px;border:1px solid}
</style>
<div id="c60" style="width:60px"><span id="s60" class="cl">aa bb cc dd ee</span></div>
<div id="c120" style="width:120px"><span id="s120" class="cl">aa bb cc dd ee</span></div>
<div id="c40" style="width:40px"><span class="cl">aa bb cc dd ee</span></div>
<div id="sl60" style="width:60px"><span class="sl">aa bb cc dd ee</span></div>
<div id="mid" style="width:80px">x <span class="cl">aa bb cc</span> y</div>
<div id="nest" style="width:80px"><span style="padding:0 6px;-webkit-box-decoration-break:clone;box-decoration-break:clone;border:1px solid"><span style="padding:0 6px;-webkit-box-decoration-break:clone;box-decoration-break:clone;border:1px solid">aa bb cc</span></span></div>
<div id="ba" style="width:60px;word-break:break-all"><span id="sb" class="cl" style="border:0">bb cc</span></div>
<div id="cd" style="width:60px"><span id="sd" class="sl">aa bb cc dd ee</span></div>
<script>
function h(id) { return Math.round(document.getElementById(id).getBoundingClientRect().height); }
function rects(id) { return [...document.getElementById(id).getClientRects()].map(function (r) { return Math.round(r.width); }).join(','); }
document.fonts.load('16px M').then(function () {
	setTimeout(function () {
		console.log('CW c60 ' + h('c60') + ' ' + rects('s60'));
		console.log('CW c120 ' + h('c120') + ' ' + rects('s120'));
		console.log('CW c40 ' + h('c40'));
		console.log('CW sl60 ' + h('sl60'));
		console.log('CW mid ' + h('mid'));
		console.log('CW nest ' + h('nest'));
		console.log('CW ba ' + h('ba') + ' ' + rects('sb'));
		console.log('CW dyn_before ' + h('cd'));
		document.getElementById('sd').className = 'cl';
		console.log('CW dyn_after ' + h('cd'));
	}, 100);
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=500 --width=400 --height=600 "$work/page.html" > "$work/out" 2>&1
grep -o 'CW .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
CW c60 60 70,70,41
CW c120 40 128,41
CW c40 100
CW sl60 60
CW mid 40
CW nest 40
CW ba 40 59,30
CW dyn_before 60
CW dyn_after 60
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-box-decoration-break-clone-wrap-host-test: PASS"
	exit 0
fi
echo "browser-box-decoration-break-clone-wrap-host-test: FAIL"
exit 1
