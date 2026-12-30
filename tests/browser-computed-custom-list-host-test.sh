#!/bin/sh
# Checks that a computed declaration lists the element's custom properties
# after the properties every element has (CSSOM, getComputedStyle): its own,
# the inherited and the registered ones, each once, and not those without a
# value; by length, item(), the index, for-in and the iterator alike.
# Last line: browser-computed-custom-list-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-computed-custom-list-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-computed-custom-list}
name=browser-computed-custom-list-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>custom properties listed</title>
<style>
@property --registered { syntax: "<length>"; inherits: false; initial-value: 3px; }
:root { --root: 1px; --both: root; --gone: x; }
#p { --own: blue; --both: own; --Case: 1; --\3042: 2; --gone: initial; --bad: var(--none); color: red; }
#p::before { content: "x"; --pseudo: 4; }
</style>
<p id="p">text</p>
<p id="q">text</p>
<script>
var p = document.getElementById('p');
var failed = 0;

function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
		return;
	}
	console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
	failed = 1;
}

/* The custom properties of a list, in one order whatever the browser's. */
function custom(names) {
	return names.filter(function (name) { return name.indexOf('--') === 0; }).sort().join(' ');
}

function byItem(style) {
	var names = [], i;
	for (i = 0; i < style.length; i++)
		names.push(style.item(i));
	return names;
}

function byKey(style) {
	var names = [], key;
	for (key in style) {
		if (/^\d+$/.test(key))
			names.push(style[key]);
	}
	return names;
}

var style = getComputedStyle(p);
var want = '--Case --both --own --registered --root --\u3042';
check('item', custom(byItem(style)), want);
check('iterator', custom(Array.from(style)), want);
check('for-in', custom(byKey(style)), want);

/* The names every element has come first, and each name has its value. */
var names = Array.from(style);
var first = names.findIndex(function (name) { return name.indexOf('--') === 0; });
check('after the others', names.slice(first).every(function (name) { return name.indexOf('--') === 0; }) && names.indexOf('color') < first, true);
check('values', names.slice(first).sort().map(function (name) { return style.getPropertyValue(name); }).join('|'), '1|own|blue|3px|1px|2');
check('past the end', style.item(names.length) + '|' + style[names.length] + '|' + (names.length in style), '|undefined|false');

/* The declaration is live. */
p.style.setProperty('--later', '5');
check('added', custom(Array.from(style)), '--Case --both --later --own --registered --root --\u3042');
p.style.removeProperty('--later');
check('removed', custom(Array.from(style)), want);

/* Another element, a pseudo-element, and an element that has no style. */
check('other', custom(Array.from(getComputedStyle(document.getElementById('q')))), '--both --gone --registered --root');
check('pseudo', custom(Array.from(getComputedStyle(p, '::before'))), '--Case --both --own --pseudo --registered --root --\u3042');
check('detached', getComputedStyle(document.createElement('p')).length, 0);
console.log('DONE ' + failed);
</script>
HTML

timeout 60 "$browser" --run --settle-ms=300 "$work/test.html" > "$work/log" 2>&1
grep -o 'FAIL .*' "$work/log"
if ! grep -q 'DONE 0' "$work/log"; then
	echo "$name: FAIL ($work/log)"
	exit 1
fi
echo "$name: PASS"
