#!/bin/sh
# Checks radial-gradient circle percentage rejection, computed gradient edge
# offset serialization, and -webkit- gradient computed serialization
# (CSS Images 3 section 3.2; CSS Images 4 section 8).
# Last line: browser-gradient-validation-legacy-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-gradient-validation-legacy-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-gradient-validation-legacy.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-gradient-validation-legacy-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>gradient validation and legacy</title>
<body>
<div id="d"></div>
<script>
var d = document.getElementById('d');
var failed = 0;

function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}

/* Target (a): circle radial gradients with percentage radius are invalid. */
var bad = [
	'radial-gradient(circle 10%, red, blue)',
	'radial-gradient(10% circle, red, blue)',
	'radial-gradient(10%, red, blue)',
	'radial-gradient(circle 0%, red, blue)',
	'radial-gradient(circle calc(1px + 10%), red, blue)',
	'repeating-radial-gradient(circle 10%, red, blue)'
];
for (var i = 0; i < bad.length; i++) {
	d.style.cssText = '';
	d.style.backgroundImage = bad[i];
	check('reject ' + bad[i], CSS.supports('background-image', bad[i]) + '|' + getComputedStyle(d).backgroundImage, 'false|none');
}

/* Target (b): computed edge offset positions serialize as calc(100% - ...). */
function checkComp(label, val, want, rtWant) {
	d.style.cssText = '';
	d.style.backgroundImage = val;
	var got = getComputedStyle(d).backgroundImage;
	check(label, got, want);
	/* Round-trip re-parse of computed value. */
	d.style.cssText = '';
	d.style.backgroundImage = got;
	check(label + ' round-trip', getComputedStyle(d).backgroundImage, rtWant || want);
}

checkComp('radial right top', 'radial-gradient(circle at right 10px top 5px, red, blue)',
	'radial-gradient(circle at calc(100% - 10px) 5px, rgb(255, 0, 0), rgb(0, 0, 255))');
checkComp('radial bottom right', 'radial-gradient(at bottom 5px right 10px, red, blue)',
	'radial-gradient(at calc(100% - 10px) calc(100% - 5px), rgb(255, 0, 0), rgb(0, 0, 255))');
checkComp('conic right top', 'conic-gradient(at right 10px top 5px, red, blue)',
	'conic-gradient(at calc(100% - 10px) 5px, rgb(255, 0, 0), rgb(0, 0, 255))');

/* Target (c): -webkit- gradients serialize in -webkit- form. */
checkComp('wk linear left', '-webkit-linear-gradient(left, red, blue)',
	'-webkit-linear-gradient(left, rgb(255, 0, 0), rgb(0, 0, 255))');
checkComp('wk linear default', '-webkit-linear-gradient(red, blue)',
	'-webkit-linear-gradient(top, rgb(255, 0, 0), rgb(0, 0, 255))');
checkComp('wk linear corner', '-webkit-linear-gradient(top left, red, blue)',
	'-webkit-linear-gradient(left top, rgb(255, 0, 0), rgb(0, 0, 255))');
checkComp('wk linear -90deg', '-webkit-linear-gradient(-90deg, red, blue)',
	'-webkit-linear-gradient(-90deg, rgb(255, 0, 0), rgb(0, 0, 255))');
checkComp('wk linear 0.5turn', '-webkit-linear-gradient(0.5turn, red, blue)',
	'-webkit-linear-gradient(180deg, rgb(255, 0, 0), rgb(0, 0, 255))');
checkComp('wk linear 0', '-webkit-linear-gradient(0, red, blue)',
	'-webkit-linear-gradient(0deg, rgb(255, 0, 0), rgb(0, 0, 255))');
checkComp('wk rep linear', '-webkit-repeating-linear-gradient(45deg, red, blue 10px)',
	'-webkit-repeating-linear-gradient(45deg, rgb(255, 0, 0), rgb(0, 0, 255) 10px)');
checkComp('wk radial default', '-webkit-radial-gradient(red, blue)',
	'-webkit-radial-gradient(center, rgb(255, 0, 0), rgb(0, 0, 255))',
	'-webkit-radial-gradient(50% 50%, rgb(255, 0, 0), rgb(0, 0, 255))');
checkComp('wk radial circle cover', '-webkit-radial-gradient(center, circle cover, red, blue)',
	'-webkit-radial-gradient(50% 50%, circle cover, rgb(255, 0, 0), rgb(0, 0, 255))');
checkComp('wk radial ellipse contain', '-webkit-radial-gradient(center, ellipse contain, red, blue)',
	'-webkit-radial-gradient(50% 50%, ellipse contain, rgb(255, 0, 0), rgb(0, 0, 255))');
checkComp('wk radial circle only', '-webkit-radial-gradient(circle, red, blue)',
	'-webkit-radial-gradient(center, circle cover, rgb(255, 0, 0), rgb(0, 0, 255))',
	'-webkit-radial-gradient(50% 50%, circle cover, rgb(255, 0, 0), rgb(0, 0, 255))');
checkComp('wk radial left top closest-side', '-webkit-radial-gradient(left top, closest-side, red, blue)',
	'-webkit-radial-gradient(0% 0%, ellipse closest-side, rgb(255, 0, 0), rgb(0, 0, 255))');
checkComp('wk radial radii', '-webkit-radial-gradient(center, 10px 20px, red, blue)',
	'-webkit-radial-gradient(50% 50%, 10px 20px, rgb(255, 0, 0), rgb(0, 0, 255))');
checkComp('wk rep radial', '-webkit-repeating-radial-gradient(red, blue 10px)',
	'-webkit-repeating-radial-gradient(center, rgb(255, 0, 0), rgb(0, 0, 255) 10px)',
	'-webkit-repeating-radial-gradient(50% 50%, rgb(255, 0, 0), rgb(0, 0, 255) 10px)');

/* Negative/non-target case 1: valid circle pixel/calc and ellipse percentage gradients stay valid. */
var good = [
	'radial-gradient(circle 10px, red, blue)',
	'radial-gradient(circle calc(1px + 2px), red, blue)',
	'radial-gradient(10px 10%, red, blue)',
	'radial-gradient(ellipse 10% 20%, red, blue)'
];
for (var j = 0; j < good.length; j++) {
	check('accept ' + good[j], CSS.supports('background-image', good[j]), true);
}

/* Negative/non-target case 2: standard linear-gradient computed form unchanged. */
checkComp('std to left top', 'linear-gradient(to left top, red, blue)',
	'linear-gradient(to left top, rgb(255, 0, 0), rgb(0, 0, 255))');
checkComp('std 180deg omitted', 'linear-gradient(180deg, red, blue)',
	'linear-gradient(rgb(255, 0, 0), rgb(0, 0, 255))');

/* Negative/non-target case 3: mixed standard and -webkit- layers preserve each form. */
checkComp('mixed layers', 'linear-gradient(red, blue), -webkit-linear-gradient(left, red, blue)',
	'linear-gradient(rgb(255, 0, 0), rgb(0, 0, 255)), -webkit-linear-gradient(left, rgb(255, 0, 0), rgb(0, 0, 255))');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
