#!/bin/sh
# Checks justify-self and align-self on absolutely positioned boxes with auto
# insets that were inline-level (an inline box, an inline block) next to a
# block-level one: after content on a line, before it, after a forced break,
# inside an inline box, on no line, and before lines that follow a block, in
# left to right and right to left blocks.
# Last line: browser-abspos-inline-level-self-align-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-abspos-inline-level-self-align-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-abspos-inline-level-self-align-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-abspos-inline-level-self-align-host-test.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>static-self-align</title>
<style>
body{margin:0;font:16px/20px monospace}
.t{position:relative;width:200px;height:60px;margin:0 200px 20px}
.t i{display:inline-block;vertical-align:top;width:30px;height:20px}
.t .m{position:absolute;width:40px;height:10px;font-size:10px;line-height:10px}
p{margin:0}
</style>
<script>
var J = ['start', 'center', 'end', 'left', 'right', 'self-start', 'self-end'];
var C = {
	after: '<i></i>#', middle: '<i></i>#<i></i>', first: '#<i></i>', broken: '<i></i><br>#', second: '<i></i><br><i></i>#',
	nested: '<i></i><span>#<i></i></span>', opened: '<span>#</span>', alone: '#', block: '<p><i></i></p>#',
	before: '<p><i></i></p>#<i></i>', text: 'ab #cd'
};
var E = {b: '<b class="m" style="@"></b>', inlineblock: '<span class="m" style="display:inline-block;@"></span>', div: '<div class="m" style="@"></div>'};
var names = [], html = '';
['ltr', 'rtl'].forEach(function (dir) {
	Object.keys(C).forEach(function (c) {
		Object.keys(E).forEach(function (e) {
			names.push(dir + ' ' + c + ' ' + e);
			J.forEach(function (j) {
				html += '<div class="t" dir="' + dir + '">' + C[c].replace('#', E[e].replace('@', 'justify-self:' + j + ';align-self:' + j)) + '</div>';
			});
		});
	});
});
document.write(html);
var boxes = document.querySelectorAll('.t');
names.forEach(function (name, n) {
	var line = J.map(function (j, k) {
		var t = boxes[n * J.length + k].getBoundingClientRect();
		var r = boxes[n * J.length + k].querySelector('.m').getBoundingClientRect();
		return Math.round(r.left - t.left) + ',' + Math.round(r.top - t.top);
	});
	console.log('SSA ' + name + ' ' + line.join(' '));
});
</script>
PAGE

BROWSER_LAYOUT_MEMO_VERIFY=1 timeout 60 "$browser" --run --width=1000 --height=800 "$work/page.html" > "$work/out" 2>&1
rc=$?
grep -o 'SSA .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
SSA ltr after b 30,0 10,5 -10,10 30,0 -10,0 30,0 -10,10
SSA ltr after inlineblock 30,0 10,5 -10,10 30,0 -10,0 30,0 -10,10
SSA ltr after div 0,20 -20,25 -40,30 0,20 -40,20 0,20 -40,30
SSA ltr middle b 30,0 10,5 -10,10 30,0 -10,0 30,0 -10,10
SSA ltr middle inlineblock 30,0 10,5 -10,10 30,0 -10,0 30,0 -10,10
SSA ltr middle div 0,20 -20,25 -40,30 0,20 -40,20 0,20 -40,30
SSA ltr first b 0,0 -20,5 -40,10 0,0 -40,0 0,0 -40,10
SSA ltr first inlineblock 0,0 -20,5 -40,10 0,0 -40,0 0,0 -40,10
SSA ltr first div 0,0 -20,5 -40,10 0,0 -40,0 0,0 -40,10
SSA ltr broken b 0,20 -20,15 -40,10 0,20 -40,20 0,20 -40,10
SSA ltr broken inlineblock 0,20 -20,15 -40,10 0,20 -40,20 0,20 -40,10
SSA ltr broken div 0,20 -20,15 -40,10 0,20 -40,20 0,20 -40,10
SSA ltr second b 30,20 10,25 -10,30 30,20 -10,20 30,20 -10,30
SSA ltr second inlineblock 30,20 10,25 -10,30 30,20 -10,20 30,20 -10,30
SSA ltr second div 0,40 -20,45 -40,50 0,40 -40,40 0,40 -40,50
SSA ltr nested b 30,0 10,5 -10,10 30,0 -10,0 30,0 -10,10
SSA ltr nested inlineblock 30,0 10,5 -10,10 30,0 -10,0 30,0 -10,10
SSA ltr nested div 0,20 -20,25 -40,30 0,20 -40,20 0,20 -40,30
SSA ltr opened b 0,0 -20,5 -40,10 0,0 -40,0 0,0 -40,10
SSA ltr opened inlineblock 0,0 -20,5 -40,10 0,0 -40,0 0,0 -40,10
SSA ltr opened div 0,0 -20,5 -40,10 0,0 -40,0 0,0 -40,10
SSA ltr alone b 0,0 0,0 0,0 0,0 0,0 0,0 0,0
SSA ltr alone inlineblock 0,0 0,0 0,0 0,0 0,0 0,0 0,0
SSA ltr alone div 0,0 80,-5 160,-10 0,0 160,0 0,0 160,-10
SSA ltr block b 0,20 0,20 0,20 0,20 0,20 0,20 0,20
SSA ltr block inlineblock 0,20 0,20 0,20 0,20 0,20 0,20 0,20
SSA ltr block div 0,20 80,15 160,10 0,20 160,20 0,20 160,10
SSA ltr before b 0,20 -20,25 -40,30 0,20 -40,20 0,20 -40,30
SSA ltr before inlineblock 0,20 -20,25 -40,30 0,20 -40,20 0,20 -40,30
SSA ltr before div 0,20 -20,25 -40,30 0,20 -40,20 0,20 -40,30
SSA ltr text b 29,0 9,5 -11,10 29,0 -11,0 29,0 -11,10
SSA ltr text inlineblock 29,0 9,5 -11,10 29,0 -11,0 29,0 -11,10
SSA ltr text div 0,20 -20,25 -40,30 0,20 -40,20 0,20 -40,30
SSA rtl after b 130,0 150,5 170,10 130,0 170,0 170,0 130,10
SSA rtl after inlineblock 130,0 150,5 170,10 130,0 170,0 170,0 130,10
SSA rtl after div 160,20 180,25 200,30 160,20 200,20 200,20 160,30
SSA rtl middle b 130,0 150,5 170,10 130,0 170,0 170,0 130,10
SSA rtl middle inlineblock 130,0 150,5 170,10 130,0 170,0 170,0 130,10
SSA rtl middle div 160,20 180,25 200,30 160,20 200,20 200,20 160,30
SSA rtl first b 160,0 180,5 200,10 160,0 200,0 200,0 160,10
SSA rtl first inlineblock 160,0 180,5 200,10 160,0 200,0 200,0 160,10
SSA rtl first div 160,0 180,5 200,10 160,0 200,0 200,0 160,10
SSA rtl broken b 160,20 180,15 200,10 160,20 200,20 200,20 160,10
SSA rtl broken inlineblock 160,20 180,15 200,10 160,20 200,20 200,20 160,10
SSA rtl broken div 160,20 180,15 200,10 160,20 200,20 200,20 160,10
SSA rtl second b 130,20 150,25 170,30 130,20 170,20 170,20 130,30
SSA rtl second inlineblock 130,20 150,25 170,30 130,20 170,20 170,20 130,30
SSA rtl second div 160,40 180,45 200,50 160,40 200,40 200,40 160,50
SSA rtl nested b 130,0 150,5 170,10 130,0 170,0 170,0 130,10
SSA rtl nested inlineblock 130,0 150,5 170,10 130,0 170,0 170,0 130,10
SSA rtl nested div 160,20 180,25 200,30 160,20 200,20 200,20 160,30
SSA rtl opened b 160,0 180,5 200,10 160,0 200,0 200,0 160,10
SSA rtl opened inlineblock 160,0 180,5 200,10 160,0 200,0 200,0 160,10
SSA rtl opened div 160,0 180,5 200,10 160,0 200,0 200,0 160,10
SSA rtl alone b 160,0 160,0 160,0 160,0 160,0 160,0 160,0
SSA rtl alone inlineblock 160,0 160,0 160,0 160,0 160,0 160,0 160,0
SSA rtl alone div 160,0 80,-5 0,-10 160,0 0,0 160,0 0,-10
SSA rtl block b 160,20 160,20 160,20 160,20 160,20 160,20 160,20
SSA rtl block inlineblock 160,20 160,20 160,20 160,20 160,20 160,20 160,20
SSA rtl block div 160,20 80,15 0,10 160,20 0,20 160,20 0,10
SSA rtl before b 160,20 180,25 200,30 160,20 200,20 200,20 160,30
SSA rtl before inlineblock 160,20 180,25 200,30 160,20 200,20 200,20 160,30
SSA rtl before div 160,20 180,25 200,30 160,20 200,20 200,20 160,30
SSA rtl text b 181,0 161,5 141,10 181,0 141,0 141,0 181,10
SSA rtl text inlineblock 181,0 161,5 141,10 181,0 141,0 141,0 181,10
SSA rtl text div 160,20 180,25 200,30 160,20 200,20 200,20 160,30
EXPECTED
if [ $rc -eq 0 ] && cmp -s "$work/expected" "$work/actual"; then
	echo "browser-abspos-inline-level-self-align-host-test: PASS"
	exit 0
fi
diff "$work/expected" "$work/actual"
echo "browser-abspos-inline-level-self-align-host-test: FAIL (exit $rc)"
exit 1
