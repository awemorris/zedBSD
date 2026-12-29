#!/bin/sh
# Checks Canvas 2D and CSS value edge cases: rgb() separator/unit validation,
# unclosed color functions at EOF, CSS-wide keywords in canvas font families,
# thick curved strokes, full-turn arcs, roundRect winding, gradient endpoints,
# zero-sized and large natural-sized SVG drawImage/createPattern, OpenType
# BASE table baselines (valid and malformed), and textRendering.
# Last line: browser-canvas-details-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-canvas-details-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-canvas-details-host-test
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-canvas-details.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=$(cd "$work" && pwd)

# Generates test fonts: one with a valid BASE table (hang=512, ideo=128, romn=0,
# upem=1024), one without BASE, and three with malformed BASE tables.
${PYTHON:-/usr/bin/python3} -I - "$work" <<'PY' || { echo "$name: FAIL (fonts)"; exit 1; }
import io, os, struct, sys
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib.tables.DefaultTable import DefaultTable

work = sys.argv[1]
order = [".notdef", "A"]
metrics = {".notdef": (512, 0), "A": (512, 0)}

def square():
	pen = TTGlyphPen(None)
	pen.moveTo((0, 0))
	pen.lineTo((0, 700))
	pen.lineTo((500, 700))
	pen.lineTo((500, 0))
	pen.closePath()
	return pen.glyph()

def make_font(base_bytes):
	builder = FontBuilder(1024, isTTF=True)
	builder.setupGlyphOrder(order)
	builder.setupGlyf({".notdef": square(), "A": square()})
	builder.setupCharacterMap({65: "A"})
	builder.setupHorizontalMetrics(metrics)
	builder.setupHorizontalHeader(ascent=800, descent=-224)
	builder.setupNameTable({"familyName": "BaseTest", "styleName": "Regular"})
	builder.setupOS2(sTypoAscender=800, sTypoDescender=-224, usWinAscent=800, usWinDescent=224)
	builder.setupPost()
	if base_bytes is not None:
		t = DefaultTable("BASE")
		t.data = base_bytes
		builder.font["BASE"] = t
	buf = io.BytesIO()
	builder.save(buf)
	return buf.getvalue()

def build_valid_base():
	# Header (8): version 1.0, horizAxisOffset=8, vertAxisOffset=0
	# Axis (4): baseTagListOffset=4, baseScriptListOffset=18
	# BaseTagList (14): count=3, tags=['hang', 'ideo', 'romn']
	# BaseScriptList (8): count=1, tag='DFLT', offset=8
	# BaseScript (6): baseValuesOffset=6, defaultMinMaxOffset=0, baseLangSysCount=0
	# BaseValues (10): defaultIdx=2, count=3, offsets=[10, 14, 18]
	# BaseCoord format 1 (4 each): hang=512, ideo=128, romn=0
	header = struct.pack(">HH HH", 1, 0, 8, 0)
	axis = struct.pack(">HH", 4, 18)
	tag_list = struct.pack(">H", 3) + b"hang" + b"ideo" + b"romn"
	script_list = struct.pack(">H4sH", 1, b"DFLT", 8)
	script = struct.pack(">HHH", 6, 0, 0)
	values = struct.pack(">HHHHH", 2, 3, 10, 14, 18)
	coords = struct.pack(">HhHhHh", 1, 512, 1, 128, 1, 0)
	return header + axis + tag_list + script_list + script + values + coords

def write(name, data):
	with open(os.path.join(work, name), "wb") as f:
		f.write(data)

valid = build_valid_base()
write("base-valid.ttf", make_font(valid))
write("base-none.ttf", make_font(None))

# Malformed 1: horizAxisOffset points past table end.
bad_offset = struct.pack(">HHHH", 1, 0, 9999, 0) + valid[8:]
write("base-bad-offset.ttf", make_font(bad_offset))

# Malformed 2: baseTagCount exceeds remaining bytes.
bad_count = bytearray(valid)
struct.pack_into(">H", bad_count, 12, 50000)
write("base-bad-count.ttf", make_font(bytes(bad_count)))

# Malformed 3: BaseCoord uses unknown format 9.
bad_format = bytearray(valid)
struct.pack_into(">H", bad_format, 46, 9)
struct.pack_into(">H", bad_format, 50, 9)
write("base-bad-format.ttf", make_font(bytes(bad_format)))
PY

# SVG test files for H (zero-sized and large natural-sized).
cat > "$work/zero-w.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="0" height="100"><rect width="100" height="100" fill="#0f0"/></svg>
SVG
cat > "$work/zero-h.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="100" height="0"><rect width="100" height="100" fill="#0f0"/></svg>
SVG
cat > "$work/zero-both.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="0" height="0"><rect width="100" height="100" fill="#0f0"/></svg>
SVG
cat > "$work/large.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="4000" height="4000">
  <rect x="0" y="0" width="2000" height="4000" fill="#ff0000"/>
  <rect x="2000" y="0" width="2000" height="4000" fill="#0000ff"/>
</svg>
SVG

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
@font-face { font-family: BaseValid; src: url(base-valid.ttf); }
@font-face { font-family: BaseNone; src: url(base-none.ttf); }
@font-face { font-family: BaseBadOff; src: url(base-bad-offset.ttf); }
@font-face { font-family: BaseBadCnt; src: url(base-bad-count.ttf); }
@font-face { font-family: BaseBadFmt; src: url(base-bad-format.ttf); }
</style>
<body style="margin:0;background:#fff">
<canvas id="c" width="200" height="200"></canvas>
<script>
var failed = 0;
function check(label, cond, detail) {
	if (cond) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + (detail ? ': ' + detail : ''));
		failed = 1;
	}
}
function near(a, b, eps) {
	return Math.abs(a - b) <= (eps || 0.01);
}

var canvas = document.getElementById('c');
var ctx = canvas.getContext('2d');

// A: rgb() syntax validation (valid 10, invalid 10).
var validRgb = [
	'rgb(10, 20, 30)',
	'rgba(10, 20, 30, 0.5)',
	'rgb(100%, 0%, 50%)',
	'rgba(100%, 0%, 50%, 50%)',
	'rgb(10, 20, 30, 50%)',
	'rgb(10 20 30)',
	'rgb(10 20 30 / 0.5)',
	'rgb(100% 20 30% / 50%)',
	'rgba(10 20 30 / 50%)',
	'rgb(none 20 30 / 0.5)'
];
var invalidRgb = [
	'rgb(10 20, 30)',
	'rgb(10, 20 30)',
	'rgb(10, 20, 30 / 0.5)',
	'rgb(10, 20, 30,)',
	'rgb(, 10, 20, 30)',
	'rgb(10,, 20, 30)',
	'rgb(10 20 30 0.5)',
	'rgb(10 20 30 /)',
	'rgb(10 20 / 30)',
	'rgb(100%, 20, 30)',
	'rgb(10, 20%, 30)',
	'rgb(10 20 30 / 0.5 / 0.5)'
];
validRgb.forEach(function (s, i) {
	ctx.fillStyle = '#010203';
	ctx.fillStyle = s;
	check('A:valid-canvas-' + i + ':' + s, ctx.fillStyle !== '#010203', 'got ' + ctx.fillStyle);
	check('A:valid-css-' + i + ':' + s, CSS.supports('color', s), 'CSS.supports false');
});
invalidRgb.forEach(function (s, i) {
	ctx.fillStyle = '#010203';
	ctx.fillStyle = s;
	check('A:invalid-canvas-' + i + ':' + s, ctx.fillStyle === '#010203', 'accepted as ' + ctx.fillStyle);
	check('A:invalid-css-' + i + ':' + s, !CSS.supports('color', s), 'CSS.supports true');
});

// B: unclosed color function at EOF.
ctx.fillStyle = '#000000';
ctx.fillStyle = 'rgb(0, 255, 0';
check('B:rgb-eof', ctx.fillStyle === '#00ff00', 'got ' + ctx.fillStyle);
ctx.fillStyle = '#000000';
ctx.fillStyle = 'rgba(0, 0, 255, 0.5';
check('B:rgba-eof', ctx.fillStyle === 'rgba(0, 0, 255, 0.5)', 'got ' + ctx.fillStyle);
ctx.fillStyle = '#000000';
ctx.fillStyle = 'rgb(255, calc(0 + 128), 0';
check('B:nested-eof', ctx.fillStyle === '#ff8000', 'got ' + ctx.fillStyle);
ctx.fillStyle = '#010203';
ctx.fillStyle = 'rgb(10, 20';
check('B:incomplete-eof-rejected', ctx.fillStyle === '#010203', 'got ' + ctx.fillStyle);

// C: CSS-wide keywords and default in canvas font family.
var badFonts = [
	'10px initial',
	'10px inherit',
	'10px unset',
	'10px revert',
	'10px revert-layer',
	'10px default',
	'10px Initial',
	'10px foo, inherit'
];
badFonts.forEach(function (f, i) {
	ctx.font = '12px sans-serif';
	ctx.font = f;
	check('C:bad-font-' + i + ':' + f, ctx.font === '12px sans-serif', 'got ' + ctx.font);
});
ctx.font = '12px sans-serif';
ctx.font = '14px "inherit"';
check('C:quoted-inherit', ctx.font.indexOf('14px ') === 0, 'got ' + ctx.font);
ctx.font = '12px sans-serif';
ctx.font = '14px inherit sans-serif';
check('C:multi-ident', ctx.font === '14px "inherit sans-serif"', 'got ' + ctx.font);

// D: thick curved strokes.
ctx.setTransform(1, 0, 0, 1, 0, 0);
ctx.clearRect(0, 0, 200, 200);
ctx.strokeStyle = '#000';
ctx.lineWidth = 100;
ctx.lineCap = 'butt';
ctx.beginPath();
ctx.arc(100, 80, 60, 0, Math.PI, false);
ctx.stroke();
var capPixelsAbove = 0;
var dData = ctx.getImageData(0, 77, 200, 2).data;
for (var p = 0; p < dData.length; p += 4) {
	if (dData[p + 3] > 0) capPixelsAbove++;
}
check('D:thick-arc-butt-cap-no-tilt', capPixelsAbove === 0, 'pixels above centerline=' + capPixelsAbove);
check('D:thick-arc-in-stroke', ctx.isPointInStroke(100, 185), 'center outer stroke missed');
check('D:thick-arc-out-stroke', !ctx.isPointInStroke(205, 78), 'point above butt cap hit');

ctx.clearRect(0, 0, 200, 200);
ctx.lineWidth = 80;
ctx.beginPath();
ctx.moveTo(60, 80);
ctx.bezierCurveTo(60, 140, 140, 140, 140, 80);
ctx.stroke();
var bAbove = 0;
var bData = ctx.getImageData(0, 77, 200, 2).data;
for (var q = 0; q < bData.length; q += 4) {
	if (bData[q + 3] > 0) bAbove++;
}
check('D:thick-bezier-butt-cap-no-tilt', bAbove === 0, 'pixels above centerline=' + bAbove);

// E: full-turn arc (clockwise and anticlockwise).
ctx.clearRect(0, 0, 200, 200);
ctx.fillStyle = '#f00';
ctx.beginPath();
ctx.arc(30, 30, 20, 0, 2 * Math.PI, true);
ctx.fill();
var e1 = ctx.getImageData(30, 30, 1, 1).data;
check('E:arc-anticlockwise-2pi', e1[0] === 255 && e1[3] === 255, 'pixel=' + Array.from(e1));

ctx.clearRect(0, 0, 200, 200);
ctx.beginPath();
ctx.arc(30, 30, 20, 2 * Math.PI, 0, false);
ctx.fill();
var e2 = ctx.getImageData(30, 30, 1, 1).data;
check('E:arc-clockwise-2pi-to-0', e2[0] === 255 && e2[3] === 255, 'pixel=' + Array.from(e2));

ctx.clearRect(0, 0, 200, 200);
ctx.beginPath();
ctx.arc(30, 30, 20, 1, 1, true);
ctx.fill();
var e3 = ctx.getImageData(30, 30, 1, 1).data;
check('E:arc-equal-angles-empty', e3[3] === 0, 'pixel=' + Array.from(e3));

// F: roundRect winding and subpath reset.
function roundRectCenter(w, h) {
	ctx.clearRect(0, 0, 200, 200);
	ctx.fillStyle = '#0f0';
	ctx.beginPath();
	ctx.roundRect(10, 10, 100, 100, 10);
	var ix = w < 0 ? 90 : 30;
	var iy = h < 0 ? 90 : 30;
	ctx.roundRect(ix, iy, w, h, 5);
	ctx.fill('nonzero');
	return ctx.getImageData(60, 60, 1, 1).data[3];
}
check('F:roundrect-neg-w-hole', roundRectCenter(-60, 60) === 0, 'alpha=' + roundRectCenter(-60, 60));
check('F:roundrect-neg-h-hole', roundRectCenter(60, -60) === 0, 'alpha=' + roundRectCenter(60, -60));
check('F:roundrect-neg-both-solid', roundRectCenter(-60, -60) === 255, 'alpha=' + roundRectCenter(-60, -60));

ctx.clearRect(0, 0, 200, 200);
ctx.strokeStyle = '#00f';
ctx.lineWidth = 4;
ctx.beginPath();
ctx.roundRect(90, 20, -60, 40, 5);
ctx.lineTo(90, 90);
ctx.stroke();
var fLine = ctx.getImageData(90, 80, 1, 1).data;
check('F:roundrect-subpath-origin', fLine[2] === 255 && fLine[3] === 255, 'pixel=' + Array.from(fLine));

// G: gradient outside [0, 1].
ctx.clearRect(0, 0, 200, 200);
var rg = ctx.createRadialGradient(50, 50, 10, 50, 50, 40);
rg.addColorStop(0, '#ff0000');
rg.addColorStop(0.0001, '#00ff00');
rg.addColorStop(0.9999, '#00ff00');
rg.addColorStop(1, '#0000ff');
ctx.fillStyle = rg;
ctx.fillRect(0, 0, 120, 120);
var gIn = ctx.getImageData(50, 50, 1, 1).data;
var gOut = ctx.getImageData(110, 110, 1, 1).data;
check('G:radial-inside-stop0', gIn[0] === 255 && gIn[1] === 0 && gIn[3] === 255, 'in=' + Array.from(gIn));
check('G:radial-outside-stop1', gOut[2] === 255 && gOut[1] === 0 && gOut[3] === 255, 'out=' + Array.from(gOut));

ctx.clearRect(0, 0, 200, 200);
var lg = ctx.createLinearGradient(20, 0, 80, 0);
lg.addColorStop(0, '#ff0000');
lg.addColorStop(0.0001, '#00ff00');
lg.addColorStop(0.9999, '#00ff00');
lg.addColorStop(1, '#0000ff');
ctx.fillStyle = lg;
ctx.fillRect(0, 0, 120, 20);
var lgLeft = ctx.getImageData(5, 10, 1, 1).data;
var lgRight = ctx.getImageData(100, 10, 1, 1).data;
check('G:linear-before-0', lgLeft[0] === 255 && lgLeft[1] === 0 && lgLeft[3] === 255, 'left=' + Array.from(lgLeft));
check('G:linear-after-1', lgRight[2] === 255 && lgRight[1] === 0 && lgRight[3] === 255, 'right=' + Array.from(lgRight));

// J: textRendering on CanvasRenderingContext2D and OffscreenCanvasRenderingContext2D.
function checkTextRendering(c, tag) {
	check('J:' + tag + '-default', c.textRendering === 'auto', 'got ' + c.textRendering);
	['optimizeSpeed', 'optimizeLegibility', 'geometricPrecision', 'auto'].forEach(function (v) {
		c.textRendering = v;
		check('J:' + tag + '-set-' + v, c.textRendering === v, 'got ' + c.textRendering);
	});
	c.textRendering = 'optimizeSpeed';
	c.textRendering = 'Auto';
	c.textRendering = 'invalid';
	check('J:' + tag + '-invalid-ignored', c.textRendering === 'optimizeSpeed', 'got ' + c.textRendering);
	c.save();
	c.textRendering = 'geometricPrecision';
	c.restore();
	check('J:' + tag + '-save-restore', c.textRendering === 'optimizeSpeed', 'got ' + c.textRendering);
	c.reset();
	check('J:' + tag + '-reset', c.textRendering === 'auto', 'got ' + c.textRendering);
}
checkTextRendering(ctx, '2d');
if (typeof OffscreenCanvas === 'function') {
	checkTextRendering(new OffscreenCanvas(50, 50).getContext('2d'), 'offscreen');
}

// H & I: async SVG and font BASE tests.
function loadImg(src) {
	return new Promise(function (resolve, reject) {
		var img = new Image();
		img.onload = function () { resolve(img); };
		img.onerror = function () { reject(new Error('load failed: ' + src)); };
		img.src = src;
	});
}

Promise.all([
	loadImg('zero-w.svg'),
	loadImg('zero-h.svg'),
	loadImg('zero-both.svg'),
	loadImg('large.svg'),
	document.fonts.load('50px BaseValid'),
	document.fonts.load('50px BaseNone'),
	document.fonts.load('50px BaseBadOff'),
	document.fonts.load('50px BaseBadCnt'),
	document.fonts.load('50px BaseBadFmt')
]).then(function (imgs) {
	// H: zero-sized SVGs draw nothing and createPattern draws nothing.
	['zero-w', 'zero-h', 'zero-both'].forEach(function (label, idx) {
		ctx.clearRect(0, 0, 200, 200);
		ctx.drawImage(imgs[idx], 0, 0);
		var px = ctx.getImageData(10, 10, 1, 1).data;
		check('H:drawImage-' + label, px[3] === 0, 'pixel=' + Array.from(px));

		ctx.clearRect(0, 0, 200, 200);
		var pat = ctx.createPattern(imgs[idx], 'repeat');
		if (pat !== null) {
			ctx.fillStyle = pat;
			ctx.fillRect(0, 0, 50, 50);
		}
		var ppx = ctx.getImageData(10, 10, 1, 1).data;
		check('H:createPattern-' + label, ppx[3] === 0, 'pixel=' + Array.from(ppx));
	});

	// H: large SVG natural size (4000x4000, left half red, right half blue).
	var wide = document.createElement('canvas');
	wide.width = 2200;
	wide.height = 50;
	var wctx = wide.getContext('2d');
	wctx.drawImage(imgs[3], 0, 0);
	var leftPx = wctx.getImageData(100, 25, 1, 1).data;
	var rightPx = wctx.getImageData(2100, 25, 1, 1).data;
	check('H:large-svg-natural-left', leftPx[0] === 255 && leftPx[2] === 0 && leftPx[3] === 255, 'left=' + Array.from(leftPx));
	check('H:large-svg-natural-right', rightPx[2] === 255 && rightPx[0] === 0 && rightPx[3] === 255, 'right=' + Array.from(rightPx));

	ctx.clearRect(0, 0, 200, 200);
	ctx.drawImage(imgs[3], 2500, 0, 1000, 1000, 0, 0, 50, 50);
	var cropPx = ctx.getImageData(25, 25, 1, 1).data;
	check('H:large-svg-source-crop', cropPx[2] === 255 && cropPx[0] === 0 && cropPx[3] === 255, 'crop=' + Array.from(cropPx));

	// I: BASE table baselines.
	ctx.font = '50px BaseValid';
	ctx.textBaseline = 'alphabetic';
	var mValid = ctx.measureText('A');
	check('I:valid-hanging', near(mValid.hangingBaseline, 25.0, 0.05), 'got ' + mValid.hangingBaseline);
	check('I:valid-ideographic', near(mValid.ideographicBaseline, 6.25, 0.05), 'got ' + mValid.ideographicBaseline);
	check('I:valid-alphabetic', near(mValid.alphabeticBaseline, 0.0, 0.01), 'got ' + mValid.alphabeticBaseline);

	ctx.textBaseline = 'ideographic';
	var mIdeo = ctx.measureText('A');
	check('I:valid-baseline-ideographic', near(mIdeo.ideographicBaseline, 0.0, 0.05) && near(mIdeo.alphabeticBaseline, -6.25, 0.05),
		'ideo=' + mIdeo.ideographicBaseline + ', alpha=' + mIdeo.alphabeticBaseline);

	ctx.font = '50px BaseNone';
	ctx.textBaseline = 'alphabetic';
	var mNone = ctx.measureText('A');
	check('I:no-base-fallback-hanging', near(mNone.hangingBaseline, mNone.fontBoundingBoxAscent * 0.8, 0.05),
		'hang=' + mNone.hangingBaseline + ', asc*0.8=' + (mNone.fontBoundingBoxAscent * 0.8));
	check('I:no-base-fallback-ideo', near(mNone.ideographicBaseline, -mNone.fontBoundingBoxDescent, 0.05),
		'ideo=' + mNone.ideographicBaseline + ', -desc=' + (-mNone.fontBoundingBoxDescent));

	['BaseBadOff', 'BaseBadCnt', 'BaseBadFmt'].forEach(function (fam) {
		ctx.font = '50px ' + fam;
		ctx.textBaseline = 'alphabetic';
		var mb = ctx.measureText('A');
		check('I:malformed-' + fam, near(mb.hangingBaseline, mb.fontBoundingBoxAscent * 0.8, 0.05) && near(mb.ideographicBaseline, -mb.fontBoundingBoxDescent, 0.05),
			'hang=' + mb.hangingBaseline + ', ideo=' + mb.ideographicBaseline);
	});

	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
}).catch(function (err) {
	console.log('FAIL async: ' + err);
	console.log('DONE FAIL');
});
</script>
HTML

(cd "$work" && timeout 60 "$browser" --run --settle-ms=1000 --width=400 --height=300 "$work/test.html") > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
