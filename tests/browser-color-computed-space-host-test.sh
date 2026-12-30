#!/bin/sh
# Checks that getComputedStyle keeps the space and the six digits of a color
# written in a space of its own (lab(), lch(), oklab(), oklch(), color(), the
# relative colors and color-mix()), for every property that takes a color and
# for the colors of box-shadow, text-shadow and drop-shadow(), through
# inheritance and the shorthands (CSS Color 4 serialization), and that a
# transition of such colors still blends them.
# Last line: browser-color-computed-space-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-color-computed-space-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-color-computed-space.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-color-computed-space-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>color spaces</title>
<style>
#parent { color: oklch(0.7 0.1 100); background-color: oklab(0.5 0.1 -0.1); border: 1px solid lab(40 10 20); }
#inherits { background-color: inherit; border-style: solid; border-top-color: currentcolor; outline-color: currentcolor; }
#same8 { color: rgb(173, 160, 82); }
#var { --c: color(display-p3 0.5 0.25 1); color: var(--c); fill: var(--c); }
</style>
<body>
<div id="d">x</div>
<div id="parent"><div id="inherits">x</div><div id="same8">x</div></div>
<div id="var">x</div>
<div id="t">x</div>
<script>
var d = document.getElementById('d');
var failed = 0;

function fail(label, got, want) {
	console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
	failed = 1;
}

function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		fail(label, got, want);
	}
}

/* The same text, each number within 0.001. */
function near(label, got, want) {
	var numbers = /-?\d+(\.\d+)?/g;
	var a = got.match(numbers) || [], b = want.match(numbers) || [], i;
	var same = got.replace(numbers, '#') === want.replace(numbers, '#') && a.length === b.length;
	for (i = 0; same && i < a.length; i++) {
		same = Math.abs(Number(a[i]) - Number(b[i])) <= 0.001;
	}
	if (same) {
		console.log('PASS ' + label);
	} else {
		fail(label, got, want);
	}
}

/*
 * Each way of writing and its computed value, on color and on background-color.  The converted values are those of CSS
 * Color 4's own matrices: red is lab(54.2905 80.8049 69.891), blue lch(29.5683 131.201 301.364) and green (#008000)
 * oklch(0.519752 0.176858 142.495).
 */
var rows = [
	['lab(20 0 10/50%)', 'lab(20 0 10 / 0.5)'],
	['lab(400 0 10)', 'lab(100 0 10)'],
	['LAB(50% 10% -10%)', 'lab(50 12.5 -12.5)'],
	['lab(50 0 0 / none)', 'lab(50 0 0 / none)'],
	['lab(0.0000123 0 0)', 'lab(0.0000123 0 0)'],
	['lab(50.1234567 0 0)', 'lab(50.1235 0 0)'],
	['lch(50 200 480deg)', 'lch(50 200 120)'],
	['oklch(70% 0.1 none)', 'oklch(0.7 0.1 none)'],
	['oklch(0.5 -0.1 -30)', 'oklch(0.5 0 330)'],
	['color(srgb 1.5 -0.2 0)', 'color(srgb 1.5 -0.2 0)'],
	['color(srgb 100% 50% 0% / 100%)', 'color(srgb 1 0.5 0)'],
	['color(display-p3 1 0 0 / 0.5)', 'color(display-p3 1 0 0 / 0.5)'],
	['color(xyz 0.1 0.2 0.3)', 'color(xyz-d65 0.1 0.2 0.3)'],
	['color(srgb none 0 0)', 'color(srgb none 0 0)'],
	['color-mix(in srgb, red, blue)', 'color(srgb 0.5 0 0.5)'],
	['color-mix(in oklab, red, blue)', 'oklab(0.539974 0.0962086 -0.0928316)'],
	['color-mix(red, blue)', 'oklab(0.539974 0.0962086 -0.0928316)'],
	['color-mix(in hsl, red 30%, lime)', 'color(srgb 0.6 1 0)'],
	['color-mix(in lch, white, blue 20%)', 'lch(85.9137 26.2403 301.364)'],
	['color-mix(in oklch, oklch(0.5 none 20), oklch(0.7 0.1 40))', 'oklch(0.6 0.1 30)'],
	['color-mix(in srgb, color(srgb none 0 0), red)', 'color(srgb 1 0 0)'],
	['color-mix(in xyz, red, blue)', 'color(xyz-d65 0.296439 0.142411 0.484861)'],
	['color-mix(in srgb, red 30%, blue 30%)', 'color(srgb 0.5 0 0.5 / 0.6)'],
	['rgb(from red r g b / 50%)', 'color(srgb 1 0 0 / 0.5)'],
	['rgb(from white 300 -20 b)', 'color(srgb 1.17647 -0.0784314 1)'],
	['rgb(from red none g b)', 'color(srgb none 0 0)'],
	['rgb(from #ff000080 r g b)', 'color(srgb 1 0 0 / 0.501961)'],
	['hsl(from red h s calc(l / 2))', 'color(srgb 0.5 0 0)'],
	['hwb(from red h w b)', 'color(srgb 1 0 0)'],
	['lab(from red 200 a b)', 'lab(100 80.8049 69.891)'],
	['oklch(from green calc(l + 0.1) c h)', 'oklch(0.619752 0.176858 142.495)'],
	['hsl(120 100% 25%)', 'rgb(0, 128, 0)'],
	['hsl(none 50% 50%)', 'rgb(191, 64, 64)'],
	['hwb(120 10% 20%)', 'rgb(26, 204, 26)'],
	['red', 'rgb(255, 0, 0)'],
	['#00ff0080', 'rgba(0, 255, 0, 0.5)']
];
rows.forEach(function(row) {
	d.style.cssText = 'color: ' + row[0] + '; background-color: ' + row[0];
	near('color ' + row[0], getComputedStyle(d).color, row[1]);
	near('background-color ' + row[0], getComputedStyle(d).backgroundColor, row[1]);
});

/* A hue that means nothing is missing in the mix. */
d.style.cssText = 'color: color-mix(in lch, white, black)';
var mixed = getComputedStyle(d).color;
var parts = /^lch\((\S+) (\S+) none\)$/.exec(mixed);
check('color-mix of white and black in lch', parts !== null && Math.abs(Number(parts[1]) - 50) < 0.5 && Math.abs(Number(parts[2])) < 0.5, true);

/* Every property that takes a color keeps the space. */
var properties = ['color', 'background-color', 'border-top-color', 'border-right-color', 'border-bottom-color', 'border-left-color',
	'outline-color', 'column-rule-color', 'text-decoration-color', 'text-emphasis-color', '-webkit-text-fill-color',
	'-webkit-text-stroke-color', 'accent-color', 'caret-color', 'fill', 'stroke', 'stop-color', 'flood-color', 'lighting-color'];
properties.forEach(function(property) {
	d.style.cssText = property + ': oklch(70% 0.1 100)';
	check('property ' + property, getComputedStyle(d).getPropertyValue(property), 'oklch(0.7 0.1 100)');
	d.style.cssText = property + ': oklch(70% 0.1 100); ' + property + ': rgb(1, 2, 3)';
	check('property ' + property + ' overridden', getComputedStyle(d).getPropertyValue(property), 'rgb(1, 2, 3)');
});

/* The shorthands' computed values and their longhands. */
var shorthands = [
	['border: 1px solid oklch(0.5 0.1 20)', 'border-top', 'border-top-color'],
	['background: oklch(0.5 0.1 20)', 'background', 'background-color'],
	['outline: 1px solid oklch(0.5 0.1 20)', 'outline', 'outline-color'],
	['column-rule: 1px solid oklch(0.5 0.1 20)', 'column-rule', 'column-rule-color'],
	['text-decoration: underline oklch(0.5 0.1 20)', 'text-decoration', 'text-decoration-color'],
	['text-emphasis: dot oklch(0.5 0.1 20)', 'text-emphasis', 'text-emphasis-color']
];
shorthands.forEach(function(row) {
	d.style.cssText = row[0];
	var whole = getComputedStyle(d).getPropertyValue(row[1]);
	if (whole !== '') {
		check('shorthand ' + row[1], whole.indexOf('oklch(0.5 0.1 20)') >= 0, true);
	}
	check('longhand ' + row[2], getComputedStyle(d).getPropertyValue(row[2]), 'oklch(0.5 0.1 20)');
});

/* currentcolor, explicit and initial, writes color's own text. */
d.style.cssText = 'color: lab(40 10 20); border-top: 1px solid; outline: 1px solid; text-decoration-color: currentcolor';
check('currentcolor border', getComputedStyle(d).borderTopColor, 'lab(40 10 20)');
check('currentcolor outline', getComputedStyle(d).outlineColor, 'lab(40 10 20)');
check('currentcolor decoration', getComputedStyle(d).textDecorationColor, 'lab(40 10 20)');
check('currentcolor caret', getComputedStyle(d).caretColor, 'lab(40 10 20)');
check('currentcolor column rule', getComputedStyle(d).columnRuleColor, 'lab(40 10 20)');

/* Inheritance. */
var parent = document.getElementById('parent');
var child = document.getElementById('inherits');
var same8 = document.getElementById('same8');
check('inherited color', getComputedStyle(child).color, 'oklch(0.7 0.1 100)');
check('background-color: inherit', getComputedStyle(child).backgroundColor, 'oklab(0.5 0.1 -0.1)');
check('border-top-color: currentcolor', getComputedStyle(child).borderTopColor, 'oklch(0.7 0.1 100)');
check('outline-color: currentcolor', getComputedStyle(child).outlineColor, 'oklch(0.7 0.1 100)');
check('parent border', getComputedStyle(parent).borderLeftColor, 'lab(40 10 20)');
check('the same 8-bit color written as rgb()', getComputedStyle(same8).color, 'rgb(173, 160, 82)');

/* A change to the same 8-bit color reaches the children. */
var made = document.createElement('div');
parent.appendChild(made);
check('inherited before the change', getComputedStyle(made).color, 'oklch(0.7 0.1 100)');
parent.style.color = 'rgb(173, 160, 82)';
check('inherited after the change to rgb()', getComputedStyle(made).color, 'rgb(173, 160, 82)');
parent.style.color = 'oklch(0.7 0.1 100)';
check('inherited after the change back', getComputedStyle(made).color, 'oklch(0.7 0.1 100)');

/* A color through var(). */
var v = document.getElementById('var');
check('var() color', getComputedStyle(v).color, 'color(display-p3 0.5 0.25 1)');
check('var() fill', getComputedStyle(v).fill, 'color(display-p3 0.5 0.25 1)');

/* A transition and an animation of such colors still blend (their values on the way are rgb()). */
var t = document.getElementById('t');
t.style.color = 'oklch(0 0 0)';
getComputedStyle(t).color;
var animation = t.animate([{ color: 'oklch(0 0 0)' }, { color: 'color(srgb 1 1 1)' }], 1000);
animation.pause();
animation.currentTime = 500;
check('animation half way', getComputedStyle(t).color, 'rgb(128, 128, 128)');
animation.cancel();
t.style.transition = 'color 100s linear';
getComputedStyle(t).color;
t.style.color = 'color(srgb 1 1 1)';
var moving = getComputedStyle(t).color;
check('transition starts near its start', /^rgb\((\d), \1, \1\)$/.test(moving), true);

/* The colors of shadows keep their space too. */
var shadows = [
	['box-shadow', 'color-mix(in srgb, red 20%, transparent) 0px 0px 1px', 'color(srgb 1 0 0 / 0.2) 0px 0px 1px 0px'],
	['box-shadow', 'oklch(0.7 0.1 100) 0 0 1px inset', 'oklch(0.7 0.1 100) 0px 0px 1px 0px inset'],
	['box-shadow', 'lab(40 10 20) 1px 1px', 'lab(40 10 20) 1px 1px 0px 0px'],
	['box-shadow', 'color(srgb 1 0 0) 1px 1px', 'color(srgb 1 0 0) 1px 1px 0px 0px'],
	['box-shadow', 'rgb(from red r g b / 50%) 1px 1px', 'color(srgb 1 0 0 / 0.5) 1px 1px 0px 0px'],
	['box-shadow', 'red 1px 1px, oklab(0.5 0.1 -0.1) 2px 2px, blue 3px 3px, lch(50 20 120) 4px 4px',
		'rgb(255, 0, 0) 1px 1px 0px 0px, oklab(0.5 0.1 -0.1) 2px 2px 0px 0px, rgb(0, 0, 255) 3px 3px 0px 0px, lch(50 20 120) 4px 4px 0px 0px'],
	['text-shadow', 'lab(40 10 20) 1px 1px', 'lab(40 10 20) 1px 1px 0px'],
	['text-shadow', 'red 1px 1px, color(display-p3 1 0 0) 2px 2px', 'rgb(255, 0, 0) 1px 1px 0px, color(display-p3 1 0 0) 2px 2px 0px'],
	['filter', 'drop-shadow(1px 1px color(srgb 1 0 0))', 'drop-shadow(color(srgb 1 0 0) 1px 1px 0px)'],
	['filter', 'blur(1px) drop-shadow(1px 1px oklch(0.7 0.1 100))', 'blur(1px) drop-shadow(oklch(0.7 0.1 100) 1px 1px 0px)'],
	['backdrop-filter', 'drop-shadow(1px 1px color-mix(in srgb, red, blue))', 'drop-shadow(color(srgb 0.5 0 0.5) 1px 1px 0px)']
];
shadows.forEach(function(row) {
	d.style.cssText = row[0] + ': ' + row[1];
	check(row[0] + ' ' + row[1], getComputedStyle(d).getPropertyValue(row[0]), row[2]);
	d.style.cssText = '';
});

/* A shadow with no color, or of currentcolor, has color's own. */
d.style.cssText = 'color: color(srgb 0 0.5 1); box-shadow: 1px 1px; text-shadow: currentcolor 1px 1px; ' +
	'filter: drop-shadow(1px 1px); backdrop-filter: drop-shadow(1px 1px currentcolor)';
var current = getComputedStyle(d);
check('box-shadow of currentcolor', current.boxShadow, 'color(srgb 0 0.5 1) 1px 1px 0px 0px');
check('text-shadow of currentcolor', current.textShadow, 'color(srgb 0 0.5 1) 1px 1px 0px');
check('filter of currentcolor', current.filter, 'drop-shadow(color(srgb 0 0.5 1) 1px 1px 0px)');
check('backdrop-filter of currentcolor', current.backdropFilter, 'drop-shadow(color(srgb 0 0.5 1) 1px 1px 0px)');
d.style.cssText = '';

/* Inheritance: inherit, and the inheritance text-shadow has by itself. */
var outer = document.createElement('div');
outer.style.cssText = 'box-shadow: oklch(0.7 0.1 100) 1px 1px; text-shadow: oklch(0.7 0.1 100) 1px 1px; ' +
	'filter: drop-shadow(1px 1px lab(40 10 20)); backdrop-filter: drop-shadow(1px 1px lab(40 10 20))';
var taken = document.createElement('div');
taken.style.cssText = 'box-shadow: inherit; filter: inherit; backdrop-filter: inherit';
var deeper = document.createElement('div');
deeper.style.cssText = 'text-shadow: inherit';
taken.appendChild(deeper);
outer.appendChild(taken);
var plain = document.createElement('div');
plain.style.cssText = 'text-shadow: rgb(173, 160, 82) 1px 1px';
outer.appendChild(plain);
document.body.appendChild(outer);
check('box-shadow: inherit', getComputedStyle(taken).boxShadow, 'oklch(0.7 0.1 100) 1px 1px 0px 0px');
check('filter: inherit', getComputedStyle(taken).filter, 'drop-shadow(lab(40 10 20) 1px 1px 0px)');
check('backdrop-filter: inherit', getComputedStyle(taken).backdropFilter, 'drop-shadow(lab(40 10 20) 1px 1px 0px)');
check('text-shadow inherited', getComputedStyle(taken).textShadow, 'oklch(0.7 0.1 100) 1px 1px 0px');
check('text-shadow: inherit', getComputedStyle(deeper).textShadow, 'oklch(0.7 0.1 100) 1px 1px 0px');
check('the same 8-bit shadow color written as rgb()', getComputedStyle(plain).textShadow, 'rgb(173, 160, 82) 1px 1px 0px');
outer.style.textShadow = 'rgb(173, 160, 82) 1px 1px';
check('text-shadow inherited after the change to rgb()', getComputedStyle(taken).textShadow, 'rgb(173, 160, 82) 1px 1px 0px');

/* A shadow's color moving is rgb(), and the declared one is written again when it stops. */
t.style.boxShadow = 'color(srgb 0 0 0) 0 0';
getComputedStyle(t).boxShadow;
var moved = t.animate([{ boxShadow: 'color(srgb 0 0 0) 0 0' }, { boxShadow: 'color(srgb 1 1 1) 0 0' }], 1000);
moved.pause();
moved.currentTime = 500;
check('shadow animation half way', getComputedStyle(t).boxShadow, 'rgb(128, 128, 128) 0px 0px 0px 0px');
moved.cancel();
t.style.transition = 'box-shadow 100s linear';
getComputedStyle(t).boxShadow;
t.style.boxShadow = 'color(srgb 1 1 1) 0 0';
check('shadow transition starts as rgb()', /^rgb\((\d), \1, \1\) /.test(getComputedStyle(t).boxShadow), true);
t.style.transition = 'none';
check('shadow transition at its end', getComputedStyle(t).boxShadow, 'color(srgb 1 1 1) 0px 0px 0px 0px');

/* A shadow taken from the parent with currentcolor in a color function is worked out again with the child's color. */
var above = document.createElement('div');
above.style.cssText = 'color: lime; box-shadow: 1px 1px color-mix(in srgb, currentcolor, red); ' +
	'text-shadow: 1px 1px color-mix(in srgb, currentcolor, red), 2px 2px blue, 3px 3px color-mix(in srgb, currentcolor, blue); ' +
	'filter: blur(1px) drop-shadow(1px 1px color-mix(in srgb, currentcolor, red)); ' +
	'backdrop-filter: drop-shadow(1px 1px color-mix(in srgb, currentcolor, blue))';
var below = document.createElement('div');
below.style.cssText = 'color: blue; box-shadow: inherit; filter: inherit; backdrop-filter: inherit';
var bare = document.createElement('div');
above.appendChild(below);
above.appendChild(bare);
document.body.appendChild(above);
check('box-shadow of the parent\'s color', getComputedStyle(above).boxShadow, 'color(srgb 0.5 0.5 0) 1px 1px 0px 0px');
check('box-shadow: inherit worked out again', getComputedStyle(below).boxShadow, 'color(srgb 0.5 0 0.5) 1px 1px 0px 0px');
check('filter: inherit worked out again', getComputedStyle(below).filter,
	'blur(1px) drop-shadow(color(srgb 0.5 0 0.5) 1px 1px 0px)');
check('backdrop-filter: inherit worked out again', getComputedStyle(below).backdropFilter,
	'drop-shadow(color(srgb 0 0 1) 1px 1px 0px)');
check('text-shadow inherited worked out again', getComputedStyle(below).textShadow,
	'color(srgb 0.5 0 0.5) 1px 1px 0px, rgb(0, 0, 255) 2px 2px 0px, color(srgb 0 0 1) 3px 3px 0px');
check('text-shadow inherited with the same color', getComputedStyle(bare).textShadow,
	'color(srgb 0.5 0.5 0) 1px 1px 0px, rgb(0, 0, 255) 2px 2px 0px, color(srgb 0 0.5 0.5) 3px 3px 0px');
above.style.color = 'red';
check('text-shadow after the parent\'s color changes', getComputedStyle(bare).textShadow,
	'color(srgb 1 0 0) 1px 1px 0px, rgb(0, 0, 255) 2px 2px 0px, color(srgb 0.5 0 0.5) 3px 3px 0px');
check('box-shadow: inherit after the parent\'s color changes', getComputedStyle(below).boxShadow,
	'color(srgb 0.5 0 0.5) 1px 1px 0px 0px');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(FAIL|DONE) ' "$work/test.out"

# A child's text shadow and inherited box shadow are painted with the color worked out of the child's color.
cat > "$work/paint.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>shadow paint</title>
<body style="margin: 0; background: white">
<div style="color: lime; text-shadow: 200px 0 color-mix(in srgb, currentcolor, red); font: bold 60px/80px sans-serif">
<div style="color: blue">MMM</div></div>
<div style="color: lime; box-shadow: 200px 0 color-mix(in srgb, currentcolor, red); width: 60px">
<div style="color: blue; box-shadow: inherit; height: 60px"></div></div>
HTML
timeout 60 "$browser" --render --output="$work/paint.ppm" --width=400 --height=140 "$work/paint.html" > "$work/paint.out" 2>&1
painted=$(/usr/bin/python3 -I - "$work/paint.ppm" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
parts = data.split(None, 4)
width, height, pixels = int(parts[1]), int(parts[2]), parts[4]
def count(top, bottom):
    found = 0
    for y in range(top, bottom):
        for x in range(200, width):
            red, green, blue = pixels[(y * width + x) * 3:(y * width + x) * 3 + 3]
            if abs(red - 128) <= 1 and green <= 1 and abs(blue - 128) <= 1:
                found += 1
    return found
print('PASS' if count(0, 80) > 50 and count(80, 140) > 3000 else 'FAIL %d %d' % (count(0, 80), count(80, 140)))
PY
)
echo "painted shadows: $painted"

if grep -q '^DONE PASS$' "$work/test.out" && [ "$painted" = PASS ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
