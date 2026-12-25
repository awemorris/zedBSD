#!/bin/sh
# Checks Web IDL interface brand checking on DOMTokenList getters, setters,
# Reflect.get, and Reflect.set for relList, sizes, sandbox, htmlFor, blocking,
# and classList (Element.classList accepts all elements; interface-specific
# properties throw TypeError on wrong elements and non-elements).
# Last line: browser-token-list-brand-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-token-list-brand-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-token-list-brand}
name=browser-token-list-brand-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>DOMTokenList brand checks</title>
<div id="div"></div>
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

var div = document.getElementById('div');
var svgRect = document.createElementNS('http://www.w3.org/2000/svg', 'rect');
var aEl = document.createElement('a');
var areaEl = document.createElement('area');
var formEl = document.createElement('form');
var linkEl = document.createElement('link');
var iframeEl = document.createElement('iframe');
var outputEl = document.createElement('output');
var scriptEl = document.createElement('script');
var styleEl = document.createElement('style');

function tryGet(C, prop, receiver) {
	try {
		Object.getOwnPropertyDescriptor(window[C].prototype, prop).get.call(receiver);
		return 'ok';
	} catch (e) {
		return e.name;
	}
}

function trySet(C, prop, receiver, val) {
	try {
		Object.getOwnPropertyDescriptor(window[C].prototype, prop).set.call(receiver, val);
		return 'ok';
	} catch (e) {
		return e.name;
	}
}

function tryReflectGet(C, prop, receiver) {
	try {
		Reflect.get(window[C].prototype, prop, receiver);
		return 'ok';
	} catch (e) {
		return e.name;
	}
}

function tryReflectSet(C, prop, receiver, val) {
	try {
		Reflect.set(window[C].prototype, prop, val, receiver);
		return 'ok';
	} catch (e) {
		return e.name;
	}
}

// Wrong element (div) and plain object ({}) must throw TypeError on interface-specific properties.
var specs = [
	['HTMLAnchorElement', 'relList', aEl],
	['HTMLAreaElement', 'relList', areaEl],
	['HTMLFormElement', 'relList', formEl],
	['HTMLLinkElement', 'relList', linkEl],
	['HTMLLinkElement', 'sizes', linkEl],
	['HTMLLinkElement', 'blocking', linkEl],
	['HTMLScriptElement', 'blocking', scriptEl],
	['HTMLStyleElement', 'blocking', styleEl],
	['HTMLIFrameElement', 'sandbox', iframeEl],
	['HTMLOutputElement', 'htmlFor', outputEl]
];

specs.forEach(function (s) {
	var C = s[0], prop = s[1], valid = s[2];
	check(C + '.' + prop + '.get(div)', tryGet(C, prop, div), 'TypeError');
	check(C + '.' + prop + '.get(obj)', tryGet(C, prop, {}), 'TypeError');
	check(C + '.' + prop + '.set(div)', trySet(C, prop, div, 'x'), 'TypeError');
	check(C + '.' + prop + '.Reflect.get(div)', tryReflectGet(C, prop, div), 'TypeError');
	check(C + '.' + prop + '.Reflect.set(div)', tryReflectSet(C, prop, div, 'x'), 'TypeError');
	check(C + '.' + prop + '.get(valid)', tryGet(C, prop, valid), 'ok');
	check(C + '.' + prop + '.set(valid)', trySet(C, prop, valid, 'x'), 'ok');
});

// Element.classList must succeed on all elements (HTML and SVG) and throw on non-elements.
check('Element.classList.get(div)', tryGet('Element', 'classList', div), 'ok');
check('Element.classList.get(svg)', tryGet('Element', 'classList', svgRect), 'ok');
check('Element.classList.get(obj)', tryGet('Element', 'classList', {}), 'TypeError');
check('Element.classList.set(div)', trySet('Element', 'classList', div, 'a b'), 'ok');
check('Element.classList.set(obj)', trySet('Element', 'classList', {}, 'a b'), 'TypeError');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
