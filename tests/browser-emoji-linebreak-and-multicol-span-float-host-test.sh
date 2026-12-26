#!/bin/sh
# Checks UAX #14 emoji line breaking (ideographic breaks around emoji while
# keeping ZWJ, skin-tone, flag pairs, VS16, and keycap sequences intact,
# and quotation marks and signs with what they stand beside) and multicol
# column-span:all clearing/fragmenting preceding floats.
# Last line: browser-emoji-linebreak-and-multicol-span-float-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-emoji-linebreak-and-multicol-span-float-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-emoji-linebreak-and-multicol-span-float}
[ -x "$browser" ] || { echo "browser-emoji-linebreak-and-multicol-span-float-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>emoji-and-span-float</title>
<style>
@font-face{font-family:M;src:url(/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf)}
body{margin:0;font:16px/20px M;width:800px}
.e{width:1px;font-size:10px}
</style>
<div class="e" id="e_smile"></div>
<div class="e" id="e_flag"></div>
<div class="e" id="e_skin"></div>
<div class="e" id="e_zwj"></div>
<div class="e" id="e_letter"></div>
<div class="e" id="e_vs"></div>
<div class="e" id="e_paren"></div>
<div class="e" id="e_key"></div>
<div class="e" id="e_quote"></div>
<div class="e" id="e_signs"></div>
<div class="e" id="e_cjk"></div>
<div class="e" id="e_tag"></div>
<div class="e" id="e_dyn"></div>
<div id="mc" style="columns:2;height:100px"><div id="mc_f" style="float:left;width:20px;height:30px"></div><div id="mc_s" style="column-span:all;height:10px"></div></div>
<script>
document.getElementById('e_smile').textContent = '\u{1f600}\u{1f600}';
document.getElementById('e_flag').textContent = '\u{1f1ef}\u{1f1f5}\u{1f1fa}\u{1f1f8}';
document.getElementById('e_skin').textContent = '\u{1f44b}\u{1f3fd}\u{1f44b}';
document.getElementById('e_zwj').textContent = '\u{1f468}\u200d\u{1f469}\u{1f600}';
document.getElementById('e_letter').textContent = 'a\u{1f600}b';
document.getElementById('e_vs').textContent = '\u2764\ufe0f\u2764\ufe0f';
document.getElementById('e_paren').textContent = '(\u{1f600})';
document.getElementById('e_key').textContent = '1\ufe0f\u20e32\ufe0f\u20e3';
document.getElementById('e_quote').textContent = '"\u{1f600}" \u2018\u{1f1ef}\u{1f1f5}\u2019';
document.getElementById('e_signs').textContent = '$\u{1f600}% +\u{1f44d}\u{1f3fd}\u00b0';
document.getElementById('e_cjk').textContent = '"\u65e5\u672c" \u20ac\u65e5%';
document.getElementById('e_tag').textContent = '\u{1f3f4}\u{e0067}\u{e0062}\u{e007f}a';
document.getElementById('e_dyn').textContent = 'a\u{1f600}';
function h(id) { return Math.round(document.getElementById(id).getBoundingClientRect().height); }
function mc_rep() {
	var o = document.getElementById('mc').getBoundingClientRect();
	var fr = [...document.getElementById('mc_f').getClientRects()].map(function (r) {
		return Math.round(r.x - o.x) + ',' + Math.round(r.y - o.y) + ',' + Math.round(r.width) + ',' + Math.round(r.height);
	}).join(';');
	var sr = document.getElementById('mc_s').getBoundingClientRect();
	return fr + ' s=' + Math.round(sr.y - o.y);
}
document.fonts.load('16px M').then(function () {
	setTimeout(function () {
		['e_smile','e_flag','e_skin','e_zwj','e_letter','e_vs','e_paren','e_key','e_quote','e_signs','e_cjk','e_tag'].forEach(function (id) {
			console.log('RES ' + id + ' ' + h(id));
		});
		console.log('RES mc_before ' + mc_rep());
		console.log('RES e_dyn_before ' + h('e_dyn'));
		document.getElementById('e_dyn').textContent = 'a\u{1f600}b';
		document.getElementById('mc_f').style.height = '50px';
		console.log('RES e_dyn_after ' + h('e_dyn'));
		console.log('RES mc_after ' + mc_rep());
	}, 100);
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=500 --width=800 --height=600 "$work/page.html" > "$work/out" 2>&1
grep -o 'RES .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
RES e_smile 40
RES e_flag 40
RES e_skin 40
RES e_zwj 40
RES e_letter 60
RES e_vs 40
RES e_paren 20
RES e_key 20
RES e_quote 40
RES e_signs 40
RES e_cjk 60
RES e_tag 40
RES mc_before 0,0,20,15 s=15
RES e_dyn_before 40
RES e_dyn_after 60
RES mc_after 0,0,20,25 s=25
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-emoji-linebreak-and-multicol-span-float-host-test: PASS"
	exit 0
fi
echo "browser-emoji-linebreak-and-multicol-span-float-host-test: FAIL"
exit 1
