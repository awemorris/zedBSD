#!/bin/sh
# Checks that non-keyword transparent colors whose packed 0xAARRGGBB value
# would equal CSS_CURRENT_COLOR (0x00000001) stay transparent rather than
# resolving as currentcolor, while genuine currentcolor still resolves to color.
# Last line: browser-color-currentcolor-sentinel-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-color-currentcolor-sentinel-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-color-currentcolor-sentinel}
name=browser-color-currentcolor-sentinel-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>color currentcolor sentinel</title>
<style>
.host {
	color: rgb(255, 0, 0);
}
#c1 { background-color: rgba(0, 0, 1, 0); }
#c2 { background-color: #00000100; }
#c3 { background-color: rgb(0 0 1 / 0.001); }
#c4 { background-color: hsla(240, 100%, 0.2%, 0); }
#c5 { background-color: hwb(240 0% 99.6% / 0); }
#c6 { background-color: color(srgb 0 0 0.00392 / 0); }
#props {
	border: 2px solid #00000100;
	outline: 2px solid rgba(0, 0, 1, 0);
	text-shadow: 1px 1px 0px #00000100;
}
#cc {
	color: rgb(10, 20, 30);
	background-color: currentcolor;
	border: 2px solid currentcolor;
	outline: 2px solid currentcolor;
	text-shadow: 1px 1px 0px currentcolor;
}
#cv {
	color: rgb(255, 0, 0);
}
</style>
<div class="host">
	<div id="c1"></div>
	<div id="c2"></div>
	<div id="c3"></div>
	<div id="c4"></div>
	<div id="c5"></div>
	<div id="c6"></div>
	<div id="props">text</div>
</div>
<div id="cc">cc</div>
<canvas id="cv" width="16" height="16"></canvas>
<script>
var failed = 0;
function check(label, ok, detail) {
	if (ok) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': ' + detail);
		failed = 1;
	}
}

window.addEventListener('load', function () {
	var cases = [
		['rgba-0-0-1-0', 'c1'],
		['hex-00000100', 'c2'],
		['rgb-0-0-1-0.001', 'c3'],
		['hsla-240-100-0.2-0', 'c4'],
		['hwb-240-0-99.6-0', 'c5'],
		['color-srgb-0-0-0.00392-0', 'c6', 'color(srgb 0 0 0.00392 / 0)']
	];
	for (var i = 0; i < cases.length; i++) {
		var label = cases[i][0];
		var el = document.getElementById(cases[i][1]);
		var bg = getComputedStyle(el).backgroundColor;
		check('bg-' + label, bg === (cases[i][2] || 'rgba(0, 0, 0, 0)'), 'got ' + bg);
	}

	var props = getComputedStyle(document.getElementById('props'));
	check('border-color-transparent', props.borderTopColor === 'rgba(0, 0, 0, 0)', 'got ' + props.borderTopColor);
	check('outline-color-transparent', props.outlineColor === 'rgba(0, 0, 0, 0)', 'got ' + props.outlineColor);
	check('text-shadow-transparent', props.textShadow.indexOf('rgba(0, 0, 0, 0)') !== -1 && props.textShadow.indexOf('255') === -1, 'got ' + props.textShadow);

	var cc = getComputedStyle(document.getElementById('cc'));
	check('currentcolor-bg', cc.backgroundColor === 'rgb(10, 20, 30)', 'got ' + cc.backgroundColor);
	check('currentcolor-border', cc.borderTopColor === 'rgb(10, 20, 30)', 'got ' + cc.borderTopColor);
	check('currentcolor-outline', cc.outlineColor === 'rgb(10, 20, 30)', 'got ' + cc.outlineColor);
	check('currentcolor-text-shadow', cc.textShadow.indexOf('rgb(10, 20, 30)') !== -1, 'got ' + cc.textShadow);

	var cv = document.getElementById('cv');
	var ctx = cv.getContext('2d');
	ctx.fillStyle = '#00000100';
	ctx.fillRect(0, 0, 16, 16);
	var px = ctx.getImageData(8, 8, 1, 1).data;
	check('canvas-fillStyle-00000100-pixel', px[0] === 0 && px[1] === 0 && px[2] === 0 && px[3] === 0,
		'got rgba(' + px[0] + ',' + px[1] + ',' + px[2] + ',' + px[3] + ') fillStyle=' + ctx.fillStyle);

	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
});
</script>
HTML

timeout 60 "$browser" --run --settle-ms=500 --width=400 --height=200 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
