#!/bin/sh
# Checks that SVG color parsing supports CSS Color 4 formats (hsl(), hsla(),
# hwb(), space-separated rgb(), lab(), color(srgb ...)) in presentation
# attributes, inline style attributes, paint-server fallbacks (url(#a) color),
# and gradient stop-color, while preserving none, currentColor, and invalid
# value fallback behavior.
# Last line: browser-svg-css-colors-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-css-colors-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-css-colors}
name=browser-svg-css-colors-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>SVG CSS colors</title>
<body>
<script>
var failed = 0;
function check(label, got, expected) {
	if (got === expected) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': expected ' + expected + ', got ' + got);
		failed = 1;
	}
}

function loadSvgPixels(svgText, width, height, points, cb) {
	var im = new Image();
	im.onload = function () {
		var c = document.createElement('canvas');
		c.width = width;
		c.height = height;
		var ctx = c.getContext('2d');
		ctx.drawImage(im, 0, 0);
		var out = points.map(function (p) {
			var d = ctx.getImageData(p[0], p[1], 1, 1).data;
			return d[0] + ',' + d[1] + ',' + d[2] + ',' + d[3];
		});
		cb(out);
	};
	im.onerror = function () { cb(null); };
	im.src = 'data:image/svg+xml,' + encodeURIComponent(svgText);
}

var colors = [
	['hsl-comma', 'hsl(0,80%,40%)', '184,20,20,255'],
	['hsl-space', 'hsl(120 80% 40%)', '20,184,20,255'],
	['hsla', 'hsla(240,80%,40%,1)', '20,20,184,255'],
	['hwb', 'hwb(60 10% 10%)', '230,230,26,255'],
	['rgb-space', 'rgb(10 200 30)', '10,200,30,255'],
	['rgb-comma', 'rgb(10,200,30)', '10,200,30,255'],
	['lab', 'lab(50 40 20)', '185,88,87,255'],
	['color-srgb', 'color(srgb 1 0 0)', '255,0,0,255']
];

var pending = 3;
function doneOne() {
	pending--;
	if (pending === 0)
		console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
}

// 1. Presentation attributes.
var attrRects = colors.map(function (c, i) {
	return '<rect x="' + (i * 3) + '" width="3" height="4" fill="' + c[1] + '"/>';
}).join('');
var attrPts = colors.map(function (_, i) { return [i * 3 + 1, 2]; });
loadSvgPixels('<svg xmlns="http://www.w3.org/2000/svg" width="24" height="4">' + attrRects + '</svg>', 24, 4, attrPts, function (out) {
	colors.forEach(function (c, i) {
		check('attr-' + c[0], out ? out[i] : 'err', c[2]);
	});
	doneOne();
});

// 2. Inline style attributes.
var styleRects = colors.map(function (c, i) {
	return '<rect x="' + (i * 3) + '" width="3" height="4" style="fill:' + c[1] + '"/>';
}).join('');
loadSvgPixels('<svg xmlns="http://www.w3.org/2000/svg" width="24" height="4">' + styleRects + '</svg>', 24, 4, attrPts, function (out) {
	colors.forEach(function (c, i) {
		check('style-' + c[0], out ? out[i] : 'err', c[2]);
	});
	doneOne();
});

// 3. Special cases: none, currentColor, invalid keeps default/inherited, url(#missing) fallback, gradient stop-color (attr + style).
// The values of a style attribute may end with !important.
var specialSvg =
	'<svg xmlns="http://www.w3.org/2000/svg" width="52" height="4">' +
	'<defs>' +
		'<linearGradient id="g1"><stop offset="0" stop-color="hsl(120 80% 40%)"/><stop offset="1" stop-color="hsl(120 80% 40%)"/></linearGradient>' +
		'<linearGradient id="g2"><stop offset="0" style="stop-color: hsl(240, 80%, 40%); stop-opacity: 1"/><stop offset="1" style="stop-color: hsl(240, 80%, 40%); stop-opacity: 1"/></linearGradient>' +
		'<linearGradient id="g3"><stop offset="0" style="stop-color:lime!important"/><stop offset="1" style="stop-color:lime ! important"/></linearGradient>' +
		'<linearGradient id="g4"><stop offset="0" style="stop-opacity:0 !important ;stop-color:red"/><stop offset="1" style="stop-color:red;stop-opacity:0!important"/></linearGradient>' +
	'</defs>' +
	'<rect x="0" width="4" height="4" fill="none"/>' +
	'<g color="hsl(0,80%,40%)"><rect x="4" width="4" height="4" fill="currentColor"/></g>' +
	'<g fill="rgb(10,200,30)"><rect x="8" width="4" height="4" fill="not-a-color"/></g>' +
	'<rect x="12" width="4" height="4" fill="url(#missing) hsl(0,80%,40%)"/>' +
	'<rect x="16" width="4" height="4" fill="url(#g1)"/>' +
	'<rect x="20" width="4" height="4" fill="url(#g2)"/>' +
	'<rect x="24" width="4" height="4" style="fill: red !important"/>' +
	'<rect x="28" width="4" height="4" style="fill:#00f!IMPORTANT;stroke:none !important"/>' +
	'<rect x="32" width="4" height="4" fill="url(#g3)"/>' +
	'<g fill="rgb(10,200,30)"><rect x="36" width="4" height="4" fill="red !important"/></g>' +
	'<g fill="rgb(10,200,30)"><rect x="40" width="4" height="4" style="fill:red !imported"/></g>' +
	'<rect x="44" width="4" height="4" fill="url(#g4)"/>' +
	'<rect x="48" width="4" height="4" style="fill:url(#missing) lime !important"/>' +
	'</svg>';
loadSvgPixels(specialSvg, 52, 4, [[2, 2], [6, 2], [10, 2], [14, 2], [18, 2], [22, 2], [26, 2], [30, 2], [34, 2], [38, 2], [42, 2], [46, 2], [50, 2]], function (out) {
	check('special-none', out ? out[0] : 'err', '0,0,0,0');
	check('special-currentColor', out ? out[1] : 'err', '184,20,20,255');
	check('special-invalid-inherits', out ? out[2] : 'err', '10,200,30,255');
	check('special-url-fallback', out ? out[3] : 'err', '184,20,20,255');
	check('special-stop-attr', out ? out[4] : 'err', '20,184,20,255');
	check('special-stop-style', out ? out[5] : 'err', '20,20,184,255');
	check('special-important-name', out ? out[6] : 'err', '255,0,0,255');
	check('special-important-hex', out ? out[7] : 'err', '0,0,255,255');
	check('special-important-stop', out ? out[8] : 'err', '0,255,0,255');
	check('special-important-attribute-invalid', out ? out[9] : 'err', '10,200,30,255');
	check('special-other-word-invalid', out ? out[10] : 'err', '10,200,30,255');
	check('special-important-stop-opacity', out ? out[11] : 'err', '0,0,0,0');
	check('special-important-url-fallback', out ? out[12] : 'err', '0,255,0,255');
	doneOne();
});
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=500 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
