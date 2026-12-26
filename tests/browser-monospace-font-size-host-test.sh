#!/bin/sh
# Checks absolute-size keyword mapping for font-family: monospace alone vs
# other font families, inheritance across family switches, em/zoom scaling,
# and dynamic font-family updates (CSS Fonts 4 section 3.5).
# Last line: browser-monospace-font-size-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-monospace-font-size-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-monospace-font-size.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-monospace-font-size-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>monospace font-size keywords</title>
<style>body{margin:0;font:16px/20px serif}</style>
<body>
<div id="o"></div>
<script>
var o = document.getElementById('o');
var failed = 0;

function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}

/* Target cases: all 8 absolute-size keywords for monospace alone. */
var table = [
	['xx-small', '9px'],
	['x-small', '10px'],
	['small', '12px'],
	['medium', '13px'],
	['large', '16px'],
	['x-large', '20px'],
	['xx-large', '26px'],
	['xxx-large', '39px']
];
for (var i = 0; i < table.length; i++) {
	o.innerHTML = '<div id="t" style="font-family:monospace;font-size:' + table[i][0] + '">a</div>';
	check('monospace ' + table[i][0], getComputedStyle(document.getElementById('t')).fontSize, table[i][1]);
}

/* Inheritance across family switches re-evaluates the keyword table. */
o.innerHTML = '<div style="font-family:serif;font-size:small"><div id="t" style="font-family:monospace">a</div></div>';
check('serif small > monospace', getComputedStyle(document.getElementById('t')).fontSize, '12px');

o.innerHTML = '<div style="font-family:monospace;font-size:small"><div id="t" style="font-family:serif">a</div></div>';
check('monospace small > serif', getComputedStyle(document.getElementById('t')).fontSize, '13px');

o.innerHTML = '<div style="font-family:monospace;font-size:small"><div id="t" style="font-size:1.5em">a</div></div>';
check('monospace small > 1.5em', getComputedStyle(document.getElementById('t')).fontSize, '18px');

o.innerHTML = '<div id="t" style="zoom:1.5;font-family:monospace;font-size:small">a</div>';
check('zoom 1.5 monospace small', getComputedStyle(document.getElementById('t')).fontSize, '12px');

/* Negative/non-target case 1: non-sole monospace families use standard table. */
var nonSole = ['monospace, monospace', 'Courier, monospace', '"monospace"'];
for (var j = 0; j < nonSole.length; j++) {
	o.innerHTML = '<div id="t">a</div>';
	var el = document.getElementById('t');
	el.style.fontFamily = nonSole[j];
	el.style.fontSize = 'small';
	check('non-sole ' + nonSole[j], getComputedStyle(el).fontSize, '13px');
}

/* Negative/non-target case 2: explicit px and em on absolute parent stay unchanged. */
o.innerHTML = '<div style="font-family:serif;font-size:20px"><div id="t" style="font-family:monospace">a</div></div>';
check('serif 20px > monospace', getComputedStyle(document.getElementById('t')).fontSize, '20px');
o.innerHTML = '<div style="font-family:serif;font-size:2em"><div id="t" style="font-family:monospace">a</div></div>';
check('serif 2em > monospace', getComputedStyle(document.getElementById('t')).fontSize, '32px');

/* Negative/non-target case 3: pre (16px from body) and medium (13px) unchanged. */
o.innerHTML = '<pre id="t">a</pre>';
check('pre inherits body 16px', getComputedStyle(document.getElementById('t')).fontSize, '16px');
o.innerHTML = '<div id="t" style="font-family:monospace;font-size:medium">a</div>';
check('monospace medium', getComputedStyle(document.getElementById('t')).fontSize, '13px');

/* Negative/non-target case 4: dynamic font-family switch and restore via script. */
o.innerHTML = '<div id="t" style="font-size:large;font-family:serif">a</div>';
var e = document.getElementById('t');
var s1 = getComputedStyle(e).fontSize;
e.style.fontFamily = 'monospace';
var s2 = getComputedStyle(e).fontSize;
e.style.fontFamily = 'serif';
var s3 = getComputedStyle(e).fontSize;
check('script family switch and restore', s1 + ' ' + s2 + ' ' + s3, '18px 16px 18px');

/* A size on its way in a transition of the parent is on no scale: the child has the size the parent shows. */
o.innerHTML = '<div id="p" style="font-size:10px;transition:font-size 1s linear -0.5s"><div id="t" style="font-family:monospace">a</div></div>';
var p = document.getElementById('p');
getComputedStyle(p).fontSize;
p.style.fontSize = 'x-large';
check('monospace in a transition', getComputedStyle(document.getElementById('t')).fontSize, '17px');

/* A pseudo-element's size too is measured from the size its element shows on its way. */
var style = document.createElement('style');
style.textContent = '#p::before,#t::before{content:"x"}.m::before{font-family:monospace}.s::before{font-family:serif}.e::before{font:1.5em monospace}.k::before{font:medium monospace}';
document.head.append(style);
function pseudo(family, name) {
	var r;

	o.innerHTML = '<div id="p" class="' + name + '" style="font-family:' + family + ';font-size:medium;transition:font-size 1s linear -0.5s">a</div>';
	p = document.getElementById('p');
	r = getComputedStyle(p).fontSize + ' ' + getComputedStyle(p, '::before').fontSize;
	p.style.fontSize = 'xx-large';
	return r + ' ' + getComputedStyle(p).fontSize + ' ' + getComputedStyle(p, '::before').fontSize;
}
check('serif > ::before monospace in a transition', pseudo('serif', 'm'), '16px 13px 24px 24px');
check('serif > ::before 1.5em monospace in a transition', pseudo('serif', 'e'), '16px 19.5px 24px 36px');
check('serif > ::before medium monospace in a transition', pseudo('serif', 'k'), '16px 13px 24px 13px');
check('monospace > ::before serif in a transition', pseudo('monospace', 's'), '13px 16px 19.5px 19.5px');
o.innerHTML = '<div id="p" style="font-size:medium;transition:font-size 1s linear -0.5s"><b id="t" class="s" style="font-family:monospace">a</b></div>';
p = document.getElementById('p');
getComputedStyle(p).fontSize;
p.style.fontSize = 'xx-large';
check('serif > monospace > ::before serif in a transition', getComputedStyle(document.getElementById('t')).fontSize + ' ' + getComputedStyle(document.getElementById('t'), '::before').fontSize, '24px 24px');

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
