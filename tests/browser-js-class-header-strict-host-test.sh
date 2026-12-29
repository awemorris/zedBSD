#!/bin/sh
# Checks that a class's heading and computed keys are strict code in a sloppy
# function too (ECMA-262 11.2.2), on the Linux host with browser --js: the
# writes and deletions there throw, and the code around the class stays
# sloppy, with the interpreter alone, with the default compilers and with the
# optimizing one.
# Last line: browser-js-class-header-strict-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-class-header-strict-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-class-header-strict}
name=browser-js-class-header-strict-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# The script: it prints a FAIL line for what is wrong, and "done" at its end.
cat > "$work/class-header-strict.js" <<'JS'
function same(what, got, want) { if (got !== want) print('FAIL ' + what + ': got ' + got + ', want ' + want); }
// What a function throws, or "none".
function thrown(run) {
	try {
		run();
	} catch (e) {
		return e.constructor.name;
	}
	return 'none';
}
var frozen = Object.freeze({ x: 1 });

same('heritage, undeclared name', thrown(function () { class C extends (undeclared1 = 1, Object) {} }), 'ReferenceError');
same('heritage, frozen property', thrown(function () { class C extends (frozen.x = 2, Object) {} }), 'TypeError');
same('heritage, frozen element', thrown(function () { class C extends (frozen['x'] = 2, Object) {} }), 'TypeError');
same('computed method key, undeclared name', thrown(function () { class C { [undeclared2 = 'k']() {} } }), 'ReferenceError');
same('computed field key, frozen property', thrown(function () { class C { [frozen.x = 'a'] = 1; } }), 'TypeError');
same('computed static key, frozen property', thrown(function () { class C { static [frozen.x = 'a']() {} } }), 'TypeError');
same('computed key, delete of a property', thrown(function () { class C { [(delete frozen.x, 'k')]() {} } }), 'TypeError');
same('computed key, delete of an element', thrown(function () { class C { [(delete frozen['x'], 'k')]() {} } }), 'TypeError');
same('heritage, compound assignment', thrown(function () { class C extends (frozen.x += 1, Object) {} }), 'TypeError');
same('heritage, increment', thrown(function () { class C extends (frozen.x++, Object) {} }), 'TypeError');
same('heritage, logical assignment', thrown(function () { class C extends (frozen.x &&= 2, Object) {} }), 'TypeError');
same('heritage, array destructuring', thrown(function () { class C extends ([frozen.x] = [2], Object) {} }), 'TypeError');
same('heritage, object destructuring', thrown(function () { class C extends ({ a: undeclared3 } = { a: 1 }, Object) {} }), 'ReferenceError');
same('heritage, for a read-only global', thrown(function () { class C extends (NaN = 1, Object) {} }), 'TypeError');
same('heritage, own name of a function expression', thrown(function f() { class C extends (f = 1, Object) {} }), 'TypeError');
same('heritage, direct eval', thrown(function () { class C extends (eval('undeclared4 = 1'), Object) {} }), 'ReferenceError');
same('heritage, with statement', thrown(function () { with (frozen) { class C extends (x = 2, Object) {} } }), 'TypeError');
same('heritage, function written there', thrown(function () { class C extends (function () { undeclared5 = 1; }(), Object) {} }), 'ReferenceError');
same('class expression', thrown(function () { (class extends (frozen.x = 2, Object) {}); }), 'TypeError');
same('after a class inside the heading', thrown(function () { class C extends (class D { [1 + 1]() {} }, frozen.x = 2, Object) {} }), 'TypeError');
same('class in eval code', thrown(function () { eval('class C extends (undeclared6 = 1, Object) {}'); }), 'ReferenceError');
same('super write on a frozen receiver', thrown(function () {
	var o = { m() { class C { [(super.y = 1, 'k')]() {} } } };
	Object.freeze(o);
	o.m();
}), 'TypeError');

// An eval there keeps its own var.
same('eval var stays in the eval', (function () { class C extends (eval('var leaked = 1'), Object) {} return typeof leaked; })(), 'undefined');

// The this of a sloppy function is what it was.
same('this of the function around', (function () { var seen; class C extends (seen = this === globalThis, Object) {} return seen; })(), true);

// The code around the class stays sloppy.
same('sloppy after the class', (function () {
	class C extends Object { [frozen.x]() {} }
	undeclared7 = 1;
	frozen.x = 2;
	delete frozen.x;
	return frozen.x;
})(), 1);

// In a strict function nothing changes.
same('strict function', thrown(function () { 'use strict'; class C extends (frozen.x = 2, Object) {} }), 'TypeError');

// Many times, so that every compiler of the engine meets it.
function often(n) {
	var throws = 0, o = { y: 0 }, i;
	for (i = 0; i < n; i++) {
		class C extends (o.y = i, Object) { [(o.y += 1, 'k')]() {} }
		if (o.y !== i + 1)
			return 'wrong value at ' + i;
		try {
			class D extends (frozen.x = i, Object) {}
		} catch (e) {
			throws++;
		}
		frozen.x = i;
	}
	return throws;
}
same('many times', often(20000), 20000);
print('done');
JS

# The interpreter alone, then the default, then the optimizing compiler.
for jit in 0 default 2; do
	if [ "$jit" = default ]; then
		output=$(unset BROWSER_JIT; timeout 300 "$browser" --js "$work/class-header-strict.js" 2>&1)
	else
		output=$(BROWSER_JIT=$jit timeout 300 "$browser" --js "$work/class-header-strict.js" 2>&1)
	fi
	code=$?
	if [ "$code" -eq 0 ] && [ "$output" = done ]; then
		echo "PASS class-header-strict jit $jit"
	else
		printf '%s\n' "$output" | head -40
		echo "FAIL class-header-strict jit $jit (exit $code)"
		status=1
	fi
done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
