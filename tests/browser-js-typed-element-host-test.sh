#!/bin/sh
# Checks reading and writing the elements of a typed array with a[i]
# (vm/interpreter.c, js/builtin_typed.c) on the Linux host with browser --js:
# every element type, indices in and out of range, values that are converted,
# buffers detached and resized, and the objects that only look like one, with
# the interpreter alone, with the default compilers and with the optimizing one.
# Last line: browser-js-typed-element-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-typed-element-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-typed-element}
name=browser-js-typed-element-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# The script: it prints a FAIL line for what is wrong, and "done" at its end.
cat > "$work/typed-element.js" <<'JS'
function check(what, ok, detail) { if (!ok) print('FAIL ' + what + (detail === undefined ? '' : ': ' + detail)); }
function same(what, got, want) { check(what, Object.is(got, want), 'got ' + String(got) + ', want ' + String(want)); }
function thrown(f) {
	try {
		f();
	} catch (e) {
		return e.constructor.name;
	}
	return 'nothing';
}

// The access is made by functions, so that each instruction sees every type and every kind of base.
function get(a, i) { return a[i]; }
function put(a, i, v) { a[i] = v; }
function strictPut(a, i, v) { 'use strict'; a[i] = v; }

var numberTypes = [Int8Array, Uint8Array, Uint8ClampedArray, Int16Array, Uint16Array, Int32Array, Uint32Array, Float16Array, Float32Array, Float64Array];
var bigTypes = [BigInt64Array, BigUint64Array];
var counted = 0;
var five = { valueOf: function () { counted++; return 5; } };
var values = [1, 200, -1, 300.7, NaN, Infinity, -Infinity, 70000, '12', undefined, five, 1.5, 2.5, -0];
var stored = [
	[1, -56, -1, 44, 0, 0, 0, 112, 12, 0, 5, 1, 2, 0],
	[1, 200, 255, 44, 0, 0, 0, 112, 12, 0, 5, 1, 2, 0],
	[1, 200, 0, 255, 0, 255, 0, 255, 12, 0, 5, 2, 2, 0],
	[1, 200, -1, 300, 0, 0, 0, 4464, 12, 0, 5, 1, 2, 0],
	[1, 200, 65535, 300, 0, 0, 0, 4464, 12, 0, 5, 1, 2, 0],
	[1, 200, -1, 300, 0, 0, 0, 70000, 12, 0, 5, 1, 2, 0],
	[1, 200, 4294967295, 300, 0, 0, 0, 70000, 12, 0, 5, 1, 2, 0],
	[1, 200, -1, 300.75, NaN, Infinity, -Infinity, Infinity, 12, NaN, 5, 1.5, 2.5, -0],
	[1, 200, -1, Math.fround(300.7), NaN, Infinity, -Infinity, 70000, 12, NaN, 5, 1.5, 2.5, -0],
	[1, 200, -1, 300.7, NaN, Infinity, -Infinity, 70000, 12, NaN, 5, 1.5, 2.5, -0]
];

function numberType(Type, want) {
	var name = Type.name, a = new Type(4), i, v;

	for (i = 0; i < values.length; i++) {
		put(a, 1, values[i]);
		same(name + ' stored ' + String(values[i] === five ? 'object' : values[i]) + ' #' + i, get(a, 1), want[i]);
		same(name + ' neighbour before #' + i, get(a, 0), 0);
		same(name + ' neighbour after #' + i, get(a, 2), 0);
		strictPut(a, 1, values[i]);
		same(name + ' stored strictly #' + i, get(a, 1), want[i]);
	}

	// The edge of the range, and beyond it.
	put(a, 0, 9);
	put(a, 3, 7);
	same(name + ' first', get(a, 0), 9);
	same(name + ' last', get(a, 3), 7);
	same(name + ' past the end', get(a, 4), undefined);
	same(name + ' far past the end', get(a, 1000000), undefined);
	same(name + ' largest int32 index', get(a, 2147483647), undefined);
	put(a, 4, 1);
	put(a, 1000000, 1);
	put(a, 2147483647, 1);
	strictPut(a, 4, 1);
	same(name + ' nothing made past the end', Object.keys(a).join(), '0,1,2,3');

	// Indices that are no element's: negative, with a fraction, and strings.
	a.constructor.prototype[-1] = 'proto';
	same(name + ' negative', get(a, -1), undefined);
	same(name + ' fraction', get(a, 1.5), undefined);
	same(name + ' string -0', get(a, '-0'), undefined);
	same(name + ' number -0 is 0', get(a, -0), 9);
	same(name + ' string index', get(a, '3'), 7);
	same(name + ' string past', get(a, '4'), undefined);
	delete a.constructor.prototype[-1];
	put(a, -1, 3);
	put(a, 1.5, 3);
	put(a, '-0', 3);
	strictPut(a, -1, 3);
	same(name + ' nothing made at bad indices', Object.getOwnPropertyNames(a).join(), '0,1,2,3');
	put(a, '2', 6);
	same(name + ' written by string', get(a, 2), 6);
	put(a, -0, 4);
	same(name + ' written by -0', get(a, 0), 4);

	// A conversion runs even when nothing is stored, and a BigInt is refused.
	counted = 0;
	put(a, 4, five);
	put(a, -1, five);
	same(name + ' valueOf out of range', counted, 2);
	same(name + ' BigInt value', thrown(function () { put(a, 0, 1n); }), 'TypeError');
	same(name + ' BigInt value out of range', thrown(function () { put(a, 9, 1n); }), 'TypeError');
	same(name + ' Symbol value', thrown(function () { put(a, 0, Symbol()); }), 'TypeError');
	same(name + ' kept after a refused value', get(a, 0), 4);

	// The value of the assignment is the right side, not what was stored.
	v = (a[1] = 300.7);
	same(name + ' value of the assignment', v, 300.7);
}

function bigType(Type) {
	var name = Type.name, a = new Type(2), isSigned = Type === BigInt64Array;

	put(a, 0, -1n);
	same(name + ' stored -1n', get(a, 0), isSigned ? -1n : 18446744073709551615n);
	put(a, 1, '12');
	same(name + ' stored string', get(a, 1), 12n);
	strictPut(a, 1, true);
	same(name + ' stored boolean', get(a, 1), 1n);
	same(name + ' number', thrown(function () { put(a, 0, 1); }), 'TypeError');
	same(name + ' double', thrown(function () { put(a, 0, 1.5); }), 'TypeError');
	same(name + ' number out of range', thrown(function () { put(a, 5, 1); }), 'TypeError');
	same(name + ' undefined', thrown(function () { put(a, 0, undefined); }), 'TypeError');
	counted = 0;
	same(name + ' object giving a number', thrown(function () { put(a, 0, five); }), 'TypeError');
	same(name + ' valueOf ran', counted, 1);
	same(name + ' kept', get(a, 0), isSigned ? -1n : 18446744073709551615n);
	same(name + ' past the end', get(a, 2), undefined);
	put(a, 2, 1n);
	same(name + ' nothing made', Object.keys(a).join(), '0,1');
}

function detached(Type, one) {
	var name = Type.name, a = new Type(4);

	put(a, 0, one);
	a.buffer.transfer();
	same(name + ' detached read', get(a, 0), undefined);
	put(a, 0, one);
	strictPut(a, 1, one);
	same(name + ' detached after write', get(a, 0), undefined);
	same(name + ' detached keys', Object.keys(a).length, 0);
}

function resized() {
	var buffer = new ArrayBuffer(8, { maxByteLength: 16 });
	var tracking = new Uint16Array(buffer), fixed = new Uint16Array(buffer, 2, 2), tail = new Uint8Array(buffer, 6);

	put(tracking, 3, 33);
	put(fixed, 1, 22);
	same('resize before', get(tracking, 3), 33);
	same('resize fixed before', get(fixed, 1), 22);
	buffer.resize(4);
	same('resize shrunk tracking past', get(tracking, 3), undefined);
	same('resize shrunk tracking kept', get(tracking, 1), 0);
	same('resize shrunk fixed out of bounds', get(fixed, 0), undefined);
	same('resize shrunk tail out of bounds', get(tail, 0), undefined);
	put(tracking, 3, 44);
	put(fixed, 0, 44);
	put(tail, 0, 44);
	buffer.resize(12);
	same('resize grown: the write was dropped', get(tracking, 3), 0);
	same('resize grown fixed again', get(fixed, 0), 0);
	put(tracking, 5, 55);
	same('resize grown tracking new part', get(tracking, 5), 55);
	same('resize grown tail', get(tail, 4), 55);
	same('resize grown past', get(tracking, 6), undefined);
}

// An object that was made again because properties were added to it.
function grown() {
	var a = new Int32Array(4), i;

	a[0] = 1;
	for (i = 0; i < 40; i++) {
		a['p' + i] = i;
		a[1] = i + 100;
		same('grown read ' + i, a[0], 1);
		same('grown write ' + i, a[1], i + 100);
		same('grown past ' + i, a[4], undefined);
	}
	same('grown property', a.p39, 39);
}

// Objects that are no typed array themselves, though one is behind them.
function behind() {
	var a = new Uint8Array(4), proxy = new Proxy(a, {}), child = Object.create(a), seen = [], trapped;

	put(proxy, 0, 5);
	same('proxy write reaches the target', get(a, 0), 5);
	same('proxy read', get(proxy, 0), 5);
	same('proxy past', get(proxy, 9), undefined);
	put(proxy, 9, 1);
	same('proxy write past', Object.keys(a).join(), '0,1,2,3');
	trapped = new Proxy(a, {
		get: function (target, key) { seen.push('get ' + key); return 'trap'; },
		set: function (target, key) { seen.push('set ' + key); return true; }
	});
	same('trapped read', get(trapped, 0), 'trap');
	put(trapped, 1, 7);
	same('traps ran', seen.join(), 'get 0,set 1');
	same('trapped write not stored', get(a, 1), 0);

	same('inherited read', get(child, 0), 5);
	same('inherited read past', get(child, 9), undefined);
	put(child, 0, 8);
	same('child has its own', Object.getOwnPropertyNames(child).join(), '0');
	same('child value', get(child, 0), 8);
	same('typed array kept', get(a, 0), 5);
	put(child, 9, 8);
	same('child takes nothing past', Object.getOwnPropertyNames(child).join(), '0');
}

// Frozen, sealed and not extensible.
function held() {
	var a = new Uint8Array(2), empty = new Uint8Array(0);

	same('freeze with elements', thrown(function () { Object.freeze(a); }), 'TypeError');
	put(a, 0, 3);
	same('written after the refused freeze', get(a, 0), 3);
	Object.preventExtensions(a);
	put(a, 1, 4);
	same('written when not extensible', get(a, 1), 4);
	same('freeze when empty', thrown(function () { Object.freeze(empty); }), 'nothing');
	same('empty read', get(empty, 0), undefined);
}

// Loops long enough for the compilers, with a change of the base and of the value in their middle.
function fill(a, n, v) {
	var i;
	for (i = 0; i < n; i++) a[i] = v + i;
}
function sum(a, n) {
	var total = 0, i;
	for (i = 0; i < n; i++) total += a[i];
	return total;
}
function hot() {
	var a = new Int32Array(1000), f = new Float64Array(1000), plain = new Array(1000).fill(0), turn;

	for (turn = 0; turn < 200; turn++) {
		fill(a, 1000, turn);
		same('int32 loop ' + turn, sum(a, 1000), 499500 + 1000 * turn);
		fill(f, 1000, turn + 0.5);
		same('float64 loop ' + turn, sum(f, 1000), 499500 + 1000 * turn + 500);
		if (turn % 50 === 49) {
			fill(plain, 1000, turn);
			same('plain loop ' + turn, sum(plain, 1000), 499500 + 1000 * turn);
			fill(a, 1000, '1');
			same('strings stored ' + turn, a[999], 1999);
		}
	}
	same('past the end in a loop', sum(a, 1001), NaN);
}

var i;
for (i = 0; i < numberTypes.length; i++) numberType(numberTypes[i], stored[i]);
for (i = 0; i < bigTypes.length; i++) bigType(bigTypes[i]);
for (i = 0; i < numberTypes.length; i++) detached(numberTypes[i], 3);
for (i = 0; i < bigTypes.length; i++) detached(bigTypes[i], 3n);
resized();
grown();
behind();
held();
hot();
print('done');
JS

# The interpreter alone, then the default, then the optimizing compiler.
for jit in 0 default 2; do
	if [ "$jit" = default ]; then
		output=$(unset BROWSER_JIT; timeout 300 "$browser" --js "$work/typed-element.js" 2>&1)
	else
		output=$(BROWSER_JIT=$jit timeout 300 "$browser" --js "$work/typed-element.js" 2>&1)
	fi
	code=$?
	if [ "$code" -eq 0 ] && [ "$output" = done ]; then
		echo "PASS typed-element jit $jit"
	else
		printf '%s\n' "$output" | head -40
		echo "FAIL typed-element jit $jit (exit $code)"
		status=1
	fi
done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
