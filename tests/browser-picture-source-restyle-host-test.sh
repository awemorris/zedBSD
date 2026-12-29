#!/bin/sh
# Checks that dynamic changes to <picture> <source> attributes (width, height,
# srcset, media, type), <source> insertion/removal/reordering, and viewport
# width changes restyle the <img>, that a <source> with only one of width or
# height does not borrow the missing side from <img>, and that identical <img>
# elements in separate <picture>s remain isolated (HTML Standard section 15.3.2).
# Last line: browser-picture-source-restyle-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-picture-source-restyle-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-picture-source-restyle}
name=browser-picture-source-restyle-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!doctype html>
<meta charset="utf-8">
<style>body { margin: 0; } .mc { width: max-content; }</style>
<div class="mc"><picture id="p1"><source id="s1" srcset="x.png" width="100" height="50"><img id="i1" width="20" height="20"></picture></div>
<div class="mc"><picture id="p2"><source id="s2" srcset="x.png" width="100" height="50"><img id="i2" width="20" height="20"></picture></div>
<div class="mc"><picture><source srcset="x.png" width="80"><img id="i_wonly" width="20" height="30"></picture></div>
<div class="mc"><picture><source srcset="x.png" height="40"><img id="i_honly" width="20" height="30"></picture></div>
<div class="mc"><picture><source srcset="x.png"><img id="i_neither" width="20" height="30"></picture></div>
<iframe id="vp" width="200" height="120" style="border:0" srcdoc='
<!doctype html>
<style>body{margin:0}.mc{width:max-content}</style>
<div class="mc"><picture><source media="(min-width:300px)" srcset="x.png" width="120" height="60"><img id="im" width="40" height="40" style="width:100%"></picture></div>
'></iframe>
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
function dim(el) {
	var cs = getComputedStyle(el);
	return cs.width + 'x' + cs.height + '|' + cs.aspectRatio;
}

var p1 = document.getElementById('p1');
var s1 = document.getElementById('s1');
var i1 = document.getElementById('i1');
var i2 = document.getElementById('i2');

// Initial state + one-sided source width/height rules
check('init-i1', dim(i1), '100pxx50px|auto 2 / 1');
check('init-i2', dim(i2), '100pxx50px|auto 2 / 1');
check('source-width-only', dim(document.getElementById('i_wonly')), '16pxx16px|auto');
check('source-height-only', dim(document.getElementById('i_honly')), '16pxx16px|auto');
check('source-neither-fallback', dim(document.getElementById('i_neither')), '20pxx30px|auto 0.666667 / 1');

// Attribute mutations on s1 (must restyle i1 and NOT affect identical i2)
s1.setAttribute('width', '200');
check('attr-width-i1', dim(i1), '200pxx50px|auto 4 / 1');
check('attr-width-i2-isolated', dim(i2), '100pxx50px|auto 2 / 1');

s1.setAttribute('height', '100');
check('attr-height-i1', dim(i1), '200pxx100px|auto 2 / 1');

s1.setAttribute('media', '(max-width:1px)');
check('attr-media-nomatch', dim(i1), '20pxx20px|auto 1 / 1');
s1.setAttribute('media', '(min-width:1px)');
check('attr-media-match', dim(i1), '200pxx100px|auto 2 / 1');

s1.setAttribute('type', 'image/unsupported');
check('attr-type-nomatch', dim(i1), '20pxx20px|auto 1 / 1');
s1.setAttribute('type', 'image/png');
check('attr-type-match', dim(i1), '200pxx100px|auto 2 / 1');

s1.setAttribute('srcset', '');
check('attr-srcset-empty', dim(i1), '20pxx20px|auto 1 / 1');
s1.setAttribute('srcset', 'x.png');
check('attr-srcset-restored', dim(i1), '200pxx100px|auto 2 / 1');

// Move s1 after i1, insert new source before i1, remove new source
p1.appendChild(s1);
check('source-moved-after-img', dim(i1), '20pxx20px|auto 1 / 1');

var sNew = document.createElement('source');
sNew.setAttribute('srcset', 'y.png');
sNew.setAttribute('width', '60');
sNew.setAttribute('height', '30');
p1.insertBefore(sNew, i1);
check('source-inserted', dim(i1), '60pxx30px|auto 2 / 1');

p1.removeChild(sNew);
check('source-removed', dim(i1), '20pxx20px|auto 1 / 1');
check('final-i2-isolated', dim(i2), '100pxx50px|auto 2 / 1');

// Viewport width change flipping <source media>
var vp = document.getElementById('vp');
vp.onload = function () {
	var im = vp.contentDocument.getElementById('im');
	check('vp-200', Math.round(im.getBoundingClientRect().width), 40);
	vp.width = '400';
	setTimeout(function () {
		check('vp-400', Math.round(im.getBoundingClientRect().width), 120);
		vp.width = '200';
		setTimeout(function () {
			check('vp-back-200', Math.round(im.getBoundingClientRect().width), 40);
			console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
		}, 100);
	}, 100);
};
</script>
HTML

timeout 60 "$browser" --run --settle-ms=800 --width=500 --height=400 "$work/test.html" > "$work/test.out" 2>&1 || {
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
