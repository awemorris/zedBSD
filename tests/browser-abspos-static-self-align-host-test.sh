#!/bin/sh
# Checks justify-self and align-self on an absolutely positioned element with
# auto insets in a block container (static-position rectangle: container width,
# zero height), plus controls (inset:0, single inset, grid parent) and dynamic
# mutation.
# Last line: browser-abspos-static-self-align-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-abspos-static-self-align-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-abspos-static-self-align}
[ -x "$browser" ] || { echo "browser-abspos-static-self-align-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>abspos-static-align</title>
<style>body{margin:0;font:16px/20px sans-serif}.c{position:relative;margin-top:20px;width:200px;height:60px}.a{position:absolute;width:20px;height:10px}</style>
<div class="c" id="c_jc"><div class="a" id="jc" style="justify-self:center"></div></div>
<div class="c" id="c_je"><div class="a" id="je" style="justify-self:end"></div></div>
<div class="c" id="c_jr"><div class="a" id="jr" style="justify-self:right"></div></div>
<div class="c" id="c_ac"><div class="a" id="ac" style="align-self:center"></div></div>
<div class="c" id="c_ae"><div class="a" id="ae" style="align-self:end"></div></div>
<div class="c" id="c_in"><div class="a" id="in" style="inset:0;justify-self:center;align-self:end"></div></div>
<div class="c" id="c_l"><div class="a" id="l" style="left:10px;justify-self:end"></div></div>
<div class="c" id="c_g" style="display:grid;justify-items:center;align-items:end"><div class="a" id="g"></div></div>
<div class="c" id="c_sp"><span class="a" id="sp" style="justify-self:center;align-self:end"></span></div>
<div class="c" id="c_bt"><button class="a" id="bt" style="justify-self:end;align-self:center;padding:0;border:0"></button></div>
<div class="c" id="c_sv"><svg class="a" id="sv" style="justify-self:center;align-self:end"></svg></div>
<div class="c" id="c_inflow">abc <div class="a" id="inflow" style="justify-self:safe center"></div></div>
<div class="c" id="c_bt2"><div>q</div><div class="a" id="bt2" style="justify-self:safe end;align-self:safe end"></div> def</div>
<div class="c" id="c_bb"><div>q</div><div class="a" id="bb" style="justify-self:end;align-self:end"></div><div>r</div></div>
<div class="c" id="c_d"><div class="a" id="d" style="justify-self:start;align-self:start"></div></div>
<script>
function pos(cid, id) {
	var p = document.getElementById(cid).getBoundingClientRect();
	var r = document.getElementById(id).getBoundingClientRect();
	return Math.round(r.x - p.x) + ',' + Math.round(r.y - p.y);
}
onload = function () {
	[['c_jc','jc'],['c_je','je'],['c_jr','jr'],['c_ac','ac'],['c_ae','ae'],
	 ['c_in','in'],['c_l','l'],['c_g','g'],['c_sp','sp'],['c_bt','bt'],
	 ['c_sv','sv'],['c_inflow','inflow'],
	 ['c_bt2','bt2'],['c_bb','bb']].forEach(function (pair) {
		console.log('POS ' + pair[1] + ' ' + pos(pair[0], pair[1]));
	});
	console.log('POS d_before ' + pos('c_d', 'd'));
	setTimeout(function () {
		var d = document.getElementById('d');
		d.style.justifySelf = 'center';
		d.style.alignSelf = 'end';
		console.log('POS d_after ' + pos('c_d', 'd'));
	}, 50);
};
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'POS .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
POS jc 90,0
POS je 180,0
POS jr 180,0
POS ac 0,-5
POS ae 0,-10
POS in 90,50
POS l 10,0
POS g 90,50
POS sp 0,0
POS bt 0,0
POS sv 0,0
POS inflow 0,20
POS bt2 0,20
POS bb 180,10
POS d_before 0,0
POS d_after 90,-10
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-abspos-static-self-align-host-test: PASS"
	exit 0
fi
echo "browser-abspos-static-self-align-host-test: FAIL"
exit 1
