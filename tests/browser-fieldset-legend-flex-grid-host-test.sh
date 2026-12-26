#!/bin/sh
# Checks fieldset with a rendered legend under display:flex and display:grid:
# the legend's overhang below the top border reduces the content box height
# available to flex/grid items, without affecting fieldsets without a legend.
# Last line: browser-fieldset-legend-flex-grid-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-fieldset-legend-flex-grid-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-fieldset-legend-flex-grid}
[ -x "$browser" ] || { echo "browser-fieldset-legend-flex-grid-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>fieldset-legend</title>
<style>
@font-face{font-family:M;src:url(/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf)}
body{margin:0;font:16px/20px M}
.col{display:flex;flex-direction:column;width:200px;margin-bottom:10px}
fieldset{margin:0;padding:0;border:2px solid}
</style>
<div class="col" id="c1"><fieldset style="display:flex;flex:0 0 auto"><legend>L</legend><div id="f1a">ab</div><div id="f1b" style="align-self:center">c</div></fieldset></div>
<div class="col" id="c2" style="height:60px"><fieldset style="display:flex;flex:0 0 auto;height:60px"><legend>L</legend><div id="f2a">ab</div><div id="f2b" style="align-self:center">c</div></fieldset></div>
<div class="col" id="c3" style="height:100px"><fieldset style="display:flex;flex:1"><legend>L</legend><div id="f3a">ab</div><div id="f3b" style="height:50%">c</div></fieldset></div>
<div class="col" id="c4"><fieldset style="display:grid;grid-auto-flow:column;flex:0 0 auto"><legend>L</legend><div id="g1a">ab</div><div id="g1b" style="align-self:center">c</div></fieldset></div>
<div class="col" id="c5" style="height:60px"><fieldset style="display:grid;grid-auto-flow:column;flex:0 0 auto;height:60px"><legend>L</legend><div id="g2a">ab</div><div id="g2b" style="align-self:center">c</div></fieldset></div>
<div class="col" id="c6" style="height:100px"><fieldset style="display:grid;grid-auto-flow:column;flex:1"><legend>L</legend><div id="g3a">ab</div><div id="g3b" style="height:50%">c</div></fieldset></div>
<div class="col" id="c7" style="height:60px"><fieldset style="display:flex;flex:0 0 auto;height:60px"><div id="nl_a">ab</div><div id="nl_b" style="align-self:center">c</div></fieldset></div>
<div class="col" id="c8" style="height:60px"><fieldset id="dyn_fs" style="display:flex;flex:0 0 auto;height:60px"><legend>L</legend><div id="da">ab</div><div id="db" style="align-self:center">c</div></fieldset></div>
<script>
function m(col, id) {
	var p = document.getElementById(col).getBoundingClientRect();
	var r = document.getElementById(id).getBoundingClientRect();
	return Math.round(r.y - p.y) + ',' + Math.round(r.height);
}
document.fonts.load('16px M').then(function () {
	setTimeout(function () {
		console.log('FS f1 ' + m('c1','f1a') + ' ' + m('c1','f1b'));
		console.log('FS f2 ' + m('c2','f2a') + ' ' + m('c2','f2b'));
		console.log('FS f3 ' + m('c3','f3a') + ' ' + m('c3','f3b'));
		console.log('FS g1 ' + m('c4','g1a') + ' ' + m('c4','g1b'));
		console.log('FS g2 ' + m('c5','g2a') + ' ' + m('c5','g2b'));
		console.log('FS g3 ' + m('c6','g3a') + ' ' + m('c6','g3b'));
		console.log('FS nl ' + m('c7','nl_a') + ' ' + m('c7','nl_b'));
		console.log('FS dyn_before ' + m('c8','da') + ' ' + m('c8','db'));
		document.getElementById('dyn_fs').style.height = '80px';
		console.log('FS dyn_after ' + m('c8','da') + ' ' + m('c8','db'));
	}, 100);
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=500 --width=400 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'FS .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
FS f1 20,20 20,20
FS f2 20,42 31,20
FS f3 20,78 20,39
FS g1 20,20 20,20
FS g2 20,42 31,20
FS g3 20,78 20,39
FS nl 2,60 22,20
FS dyn_before 20,42 31,20
FS dyn_after 20,62 41,20
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-fieldset-legend-flex-grid-host-test: PASS"
	exit 0
fi
echo "browser-fieldset-legend-flex-grid-host-test: FAIL"
exit 1
