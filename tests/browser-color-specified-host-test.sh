#!/bin/sh
# Checks that a color's declared value (element.style, cssText, a rule's
# cssText) is serialized as CSS Color 4 and 5 and other browsers do: lab(),
# lch(), oklab(), oklch(), color(), relative colors, color-mix() and
# contrast-color(), alone and inside gradients and shorthands.
# Last line: browser-color-specified-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-color-specified-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-color-specified.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-color-specified-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>specified colors</title>
<style id="s">
#r { color: oklch(70% .1 none); background: color-mix(in oklab, #f00, blue); }
</style>
<body style="color: rgb(10, 20, 30)">
<div id="d">x</div>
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

function set(property, value) {
	d.style.cssText = '';
	d.style.setProperty(property, value);
	return d.style.getPropertyValue(property);
}

function computed(value) {
	set('background-color', value);
	return getComputedStyle(d).backgroundColor;
}

/* Each way of writing, what it reads back as, the same again, and the same computed color. */
var rows = [
	['lab(20 0 10/50%)', 'lab(20 0 10 / 0.5)'],
	['lab(400 0 10)', 'lab(100 0 10)'],
	['LAB(50% 10% -10%)', 'lab(50 12.5 -12.5)'],
	['lab(calc(50 + 10) 0 0)', 'lab(calc(60) 0 0)'],
	['lab(50.1234567 0 0)', 'lab(50.1235 0 0)'],
	['lch(50 200 480deg)', 'lch(50 200 120)'],
	['oklch(70% 0.1 none)', 'oklch(0.7 0.1 none)'],
	['oklch(0.5 -0.1 -30)', 'oklch(0.5 0 330)'],
	['oklch(0.5 0.1 0.5turn)', 'oklch(0.5 0.1 180)'],
	['oklab(0.5 none -0.1 / none)', 'oklab(0.5 none -0.1 / none)'],
	['color(srgb .2 .2 25%)', 'color(srgb 0.2 0.2 0.25)'],
	['color(srgb 100% 50% 0% / 100%)', 'color(srgb 1 0.5 0)'],
	['color(srgb calc(0.1 + 0.2) 0 0)', 'color(srgb 0.3 0 0)'],
	['color(xyz 0.1 0.2 0.3)', 'color(xyz-d65 0.1 0.2 0.3)'],
	['color-mix(in oklab, red, blue)', 'color-mix(red, blue)'],
	['color-mix(in oklab, red 50%, blue)', 'color-mix(red, blue)'],
	['color-mix(in srgb, red, blue 50%)', 'color-mix(in srgb, red, blue)'],
	['color-mix(in srgb, 30% red, blue)', 'color-mix(in srgb, red 30%, blue 70%)'],
	['color-mix(in srgb, red 30%, blue 30%)', 'color-mix(in srgb, red 30%, blue 30%)'],
	['color-mix(in hsl shorter hue, red, blue)', 'color-mix(in hsl, red, blue)'],
	['color-mix(in hsl longer hue, red, blue)', 'color-mix(in hsl longer hue, red, blue)'],
	['color-mix(in xyz, red, blue)', 'color-mix(in xyz-d65, red, blue)'],
	['color-mix(in srgb, #f00 10%, transparent)', 'color-mix(in srgb, rgb(255, 0, 0) 10%, transparent 90%)'],
	['color-mix(in lch, currentcolor 10%, transparent)', 'color-mix(in lch, currentcolor 10%, transparent 90%)'],
	['COLOR-MIX(IN SRGB, Red, color-mix(in oklab, #000, oklch(70% 0.1 100)))', 'color-mix(in srgb, red, color-mix(rgb(0, 0, 0), oklch(0.7 0.1 100)))'],
	['rgb(from #ff000080 r g b)', 'rgb(from rgba(255, 0, 0, 0.5) r g b)'],
	['color(from red xyz x y z)', 'color(from red xyz-d65 x y z)'],
	['oklch(from oklch(70% .1 100) l c h)', 'oklch(from oklch(0.7 0.1 100) l c h)'],
	['contrast-color( currentcolor )', 'contrast-color(currentcolor)'],
	['contrast-color(#777)', 'contrast-color(rgb(119, 119, 119))'],
	['hwb(120 10% 20%)', 'rgb(26, 204, 26)'],
	['#00ff0080', 'rgba(0, 255, 0, 0.5)']
];
rows.forEach(function(row) {
	var before = computed(row[0]);
	var got = set('background-color', row[0]);
	check(row[0], got, row[1]);
	check('again ' + row[0], set('background-color', got), row[1]);
	check('computed ' + row[0], computed(got), before);
});

/* Inside a gradient, a shorthand and light-dark(). */
check('gradient', set('background-image', 'linear-gradient(red, oklch(70% 0.1 100))'), 'linear-gradient(red, oklch(0.7 0.1 100))');
check('border', set('border', '1px solid oklch(70% 0.1 100)'), '1px solid oklch(0.7 0.1 100)');
check('box-shadow', set('box-shadow', 'lab(50% 0 0) 1px 2px'), 'lab(50 0 0) 1px 2px');
check('light-dark', set('color', 'light-dark(lab(50% 0 0), #f00)'), 'light-dark(lab(50 0 0), rgb(255, 0, 0))');
d.style.cssText = 'color: oklch(70% .1 none)';
check('cssText', d.style.cssText, 'color: oklch(0.7 0.1 none);');
var rule = document.getElementById('s').sheet.cssRules[0].cssText;
check('rule color', rule.indexOf('color: oklch(0.7 0.1 none)') >= 0, true);
check('rule background', rule.indexOf('color-mix(rgb(255, 0, 0), blue)') >= 0, true);

/* What stays as written. */
check('var()', set('background-color', 'color-mix(in srgb, var(--a), #f00)'), 'color-mix(in srgb, var(--a), #f00)');
check('calc percentage', set('background-color', 'color-mix(in srgb, red calc(10% + 5%), blue)'), 'color-mix(in srgb, red calc(15%), blue)');
check('calc percentage with hex', set('background-color', 'color-mix(in srgb, #f00 calc(10%), blue)'), 'color-mix(in srgb, rgb(255, 0, 0) calc(10%), blue)');
check('rgb var()', set('background-color', 'rgb(var(--r), 0, 0)'), 'rgb(var(--r), 0, 0)');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
