#!/bin/sh
# Checks that width and height HTML attributes on img, video, input[type=image],
# canvas, and matching <picture><source> elements generate the aspect-ratio:
# auto W / H presentational hint, that author CSS aspect-ratio wins, and that
# surrounding text does not shift before and after an image arrives (HTML
# Standard section 15.3.2).
# Last line: browser-replaced-aspect-ratio-attr-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-replaced-aspect-ratio-attr-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-replaced-aspect-ratio-attr}
name=browser-replaced-aspect-ratio-attr-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!doctype html>
<meta charset="utf-8">
<style>
body { margin: 0; font: 16px/20px sans-serif; }
.mc { width: max-content; }
input[type=image] { border: 0; padding: 0; }
</style>
<div class="mc"><img id="img1" width="24" height="12" style="width:100%"></div>
<div class="mc"><img id="img2" width="24" height="24" style="width:100%"></div>
<div class="mc"><img id="img_noh" width="24" style="width:100%"></div>
<div class="mc"><img id="img_pct" width="50%" height="20" style="width:100%"></div>
<div class="mc"><img id="img_override" width="24" height="12" style="width:100%;aspect-ratio:1/2"></div>
<div class="mc"><video id="vid1" width="40" height="20" style="width:100%"></video></div>
<div class="mc"><input id="inp1" type="image" width="40" height="20" style="width:100%"></div>
<div class="mc"><input id="inp_txt" type="text" width="40" height="20"></div>
<div class="mc"><canvas id="can1" width="40" height="20" style="width:100%"></canvas></div>
<div class="mc"><canvas id="can_override" width="40" height="20" style="width:100%;aspect-ratio:1/2"></canvas></div>
<div class="mc"><picture><source srcset="x.png" width="80" height="40"><img id="pic1" width="20" height="20" style="width:100%"></picture></div>
<div class="mc"><picture><source media="(max-width:1px)" srcset="x.png" width="80" height="40"><img id="pic2" width="20" height="20" style="width:100%"></picture></div>
<div class="mc"><picture><source media="(min-width:1px)" srcset="x.png" width="60" height="20"><img id="pic3" style="width:100%"></picture></div>
<div style="width:200px">
	<img id="cls_img" width="100" height="50" style="display:block;width:100%;height:auto">
	<p id="cls_after" style="margin:0">Surrounding text</p>
</div>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + got + ' want ' + want);
		failed = 1;
	}
}
function box(id) {
	var el = document.getElementById(id);
	var r = el.getBoundingClientRect();
	var pr = el.parentElement.getBoundingClientRect();
	return Math.round(r.width) + 'x' + Math.round(r.height) + '/' + Math.round(pr.width);
}
function ar(id) {
	return getComputedStyle(document.getElementById(id)).aspectRatio;
}

check('img-24x12-box', box('img1'), '24x12/24');
check('img-24x12-ar', ar('img1'), 'auto 2 / 1');
check('img-24x24-box', box('img2'), '24x24/24');
check('img-24x24-ar', ar('img2'), 'auto 1 / 1');
check('img-no-height-box', box('img_noh'), '0x0/0');
check('img-no-height-ar', ar('img_noh'), 'auto');
check('img-percent-ar', ar('img_pct'), 'auto');
check('img-style-wins-box', box('img_override'), '6x12/6');
check('img-style-wins-ar', ar('img_override'), '0.5 / 1');
check('video-box', box('vid1'), '40x20/40');
check('video-ar', ar('vid1'), 'auto 2 / 1');
check('input-image-box', box('inp1'), '40x20/40');
check('input-image-ar', ar('inp1'), 'auto 2 / 1');
check('input-text-ar', ar('inp_txt'), 'auto');
check('canvas-box', box('can1'), '40x20/40');
check('canvas-ar', ar('can1'), 'auto 2 / 1');
check('canvas-style-wins-ar', ar('can_override'), '0.5 / 1');
check('picture-source-match-box', box('pic1'), '80x40/80');
check('picture-source-match-ar', ar('pic1'), 'auto 2 / 1');
check('picture-source-nomatch-box', box('pic2'), '20x20/20');
check('picture-source-nomatch-ar', ar('pic2'), 'auto 1 / 1');
check('picture-source-only-box', box('pic3'), '60x20/60');
check('picture-source-only-ar', ar('pic3'), 'auto 3 / 1');

var clsImg = document.getElementById('cls_img');
var clsAfter = document.getElementById('cls_after');
var beforeImgH = Math.round(clsImg.getBoundingClientRect().height);
var beforeTextTop = Math.round(clsAfter.getBoundingClientRect().top);
clsImg.onload = function () {
	var afterImgH = Math.round(clsImg.getBoundingClientRect().height);
	var afterTextTop = Math.round(clsAfter.getBoundingClientRect().top);
	check('cls-before-img-height', beforeImgH, 100);
	check('cls-after-img-height', afterImgH, 100);
	check('cls-no-text-shift', afterTextTop - beforeTextTop, 0);
	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
};
clsImg.src = 'data:image/svg+xml,' + encodeURIComponent('<svg xmlns="http://www.w3.org/2000/svg" width="100" height="50"><rect width="100" height="50" fill="green"/></svg>');
</script>
HTML

timeout 60 "$browser" --run --settle-ms=500 --width=400 --height=600 "$work/test.html" > "$work/test.out" 2>&1 || {
	echo "$name: FAIL (run)"
	exit 1
}
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
