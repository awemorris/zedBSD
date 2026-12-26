#!/bin/sh
# Checks ECMAScript standard library prelude additions in a real browser page
# (and inside a dedicated Worker), including valid cases, error cases, and
# resilience after page scripts tamper with built-in prototypes.
# Last line: browser-js-ecma-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-ecma-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-js-ecma-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-js-ecma.XXXXXX") || exit 1
fi
status=0

cat > "$work/worker.js" <<'JS'
var ok =
	typeof String.prototype.bold === 'function' &&
	typeof Object.fromEntries === 'function' &&
	typeof Object.groupBy === 'function' &&
	typeof Map.groupBy === 'function' &&
	typeof Promise.try === 'function' &&
	typeof RegExp.escape === 'function' &&
	typeof Map.prototype.getOrInsert === 'function' &&
	typeof WeakMap.prototype.getOrInsertComputed === 'function' &&
	typeof Math.sumPrecise === 'function' &&
	typeof Set.prototype.union === 'function';
postMessage(ok ? 'worker-ok' : 'worker-missing');
JS

cat > "$work/ecma.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<script>
function check(what, ok, detail) {
	if (!ok) console.log('FAIL ' + what + (detail === undefined ? '' : ': ' + detail));
}
function same(what, got, want) {
	check(what, Object.is(got, want), 'got ' + String(got) + ', want ' + String(want));
}
function throwsType(what, fn, Ctor) {
	var threw = false;
	try { fn(); } catch (e) {
		threw = true;
		check(what + ' type', e instanceof Ctor, 'got ' + String(e));
	}
	check(what + ' throws', threw);
}

// 1. String.prototype HTML wrapper methods
same('bold', 'hi'.bold(), '<b>hi</b>');
same('anchor escape', 'x'.anchor('a"b'), '<a name="a&quot;b">x</a>');
same('link escape', 'x'.link('"u"'), '<a href="&quot;u&quot;">x</a>');
same('fontsize', 'x'.fontsize(7), '<font size="7">x</font>');
throwsType('bold null this', function () { String.prototype.bold.call(null); }, TypeError);
throwsType('anchor symbol attr', function () { 'x'.anchor(Symbol()); }, TypeError);

// 2. Object.fromEntries
var fe = Object.fromEntries([['a', 1], ['__proto__', 42]]);
same('fromEntries a', fe.a, 1);
same('fromEntries __proto__ own', Object.getOwnPropertyDescriptor(fe, '__proto__').value, 42);
same('fromEntries proto intact', Object.getPrototypeOf(fe), Object.prototype);
throwsType('fromEntries non-object entry', function () { Object.fromEntries([1]); }, TypeError);
var closedFE = false;
var iterFE = {};
iterFE[Symbol.iterator] = function () {
	return {
		next: function () { return { value: 1, done: false }; },
		return: function () { closedFE = true; return { done: true }; }
	};
};
throwsType('fromEntries closes iterator', function () { Object.fromEntries(iterFE); }, TypeError);
check('fromEntries iterator closed', closedFE);

// 3. Object.groupBy and Map.groupBy
var og = Object.groupBy([1, 2, 3, 4], function (n) { return n % 2 === 0 ? 'even' : 'odd'; });
same('Object.groupBy proto null', Object.getPrototypeOf(og), null);
same('Object.groupBy even', og.even.join(','), '2,4');
same('Object.groupBy odd', og.odd.join(','), '1,3');
throwsType('Object.groupBy non-callable', function () { Object.groupBy([1], null); }, TypeError);

var mg = Map.groupBy([-0, 0], function (x) { return x; });
same('Map.groupBy -0 canonicalized', mg.size, 1);
same('Map.groupBy key +0', Object.is(Array.from(mg.keys())[0], 0), true);
throwsType('Map.groupBy null items', function () { Map.groupBy(null, function () {}); }, TypeError);

// 4. Promise.try
var sentinel = Promise.resolve(99);
same('Promise.try avoids wrap', Promise.try(function () { return sentinel; }), sentinel);
throwsType('Promise.try non-object this', function () { Promise.try.call(null, function () {}); }, TypeError);
var pt1 = Promise.try(function (a, b) { return a + b; }, 20, 22);
var pt2 = Promise.try(function () { throw new RangeError('boom'); });

// 5. RegExp.escape
same('RegExp.escape leading alnum', RegExp.escape('abc'), '\\x61bc');
same('RegExp.escape syntax chars', RegExp.escape('a.b+c?'), '\\x61\\.b\\+c\\?');
same('RegExp.escape whitespace', RegExp.escape('\t\n '), '\\t\\n\\x20');
same('RegExp.escape lone surrogate', RegExp.escape('\ud800'), '\\ud800');
same('RegExp.escape surrogate pair', RegExp.escape('\ud83d\ude00'), '\ud83d\ude00');
throwsType('RegExp.escape non-string', function () { RegExp.escape(123); }, TypeError);

// 6. Map / WeakMap getOrInsert & getOrInsertComputed
var m = new Map();
same('Map.getOrInsert insert', m.getOrInsert(-0, 'z'), 'z');
same('Map.getOrInsert hit', m.getOrInsert(0, 'other'), 'z');
same('Map.getOrInsertComputed overwrite', m.getOrInsertComputed('k', function (k) { m.set(k, 'inner'); return 'outer'; }), 'outer');
same('Map.getOrInsertComputed stored', m.get('k'), 'outer');
throwsType('Map.getOrInsertComputed bad cb', function () { m.getOrInsertComputed('x', 123); }, TypeError);

var wm = new WeakMap();
var wk = {};
same('WeakMap.getOrInsert', wm.getOrInsert(wk, 7), 7);
same('WeakMap.getOrInsert hit', wm.getOrInsert(wk, 8), 7);
var cbCalled = false;
throwsType('WeakMap invalid key before cb', function () {
	wm.getOrInsertComputed(123, function () { cbCalled = true; return 1; });
}, TypeError);
check('WeakMap cb not called', !cbCalled);

// 7. Math.sumPrecise
same('Math.sumPrecise empty', Math.sumPrecise([]), -0);
same('Math.sumPrecise exact', Math.sumPrecise([1e20, 0.1, -1e20]), 0.1);
same('Math.sumPrecise no intermediate overflow', Math.sumPrecise([Number.MAX_VALUE, Number.MAX_VALUE, -Number.MAX_VALUE, -Number.MAX_VALUE, 5]), 5);
throwsType('Math.sumPrecise non-number', function () { Math.sumPrecise([1, '2']); }, TypeError);

// 8. Set.prototype set methods
var s1 = new Set([1, 2, 3]);
var s2 = new Set([2, 3, 4]);
same('Set.union', Array.from(s1.union(s2)).join(','), '1,2,3,4');
same('Set.intersection', Array.from(s1.intersection(s2)).join(','), '2,3');
same('Set.difference', Array.from(s1.difference(s2)).join(','), '1');
same('Set.symmetricDifference', Array.from(s1.symmetricDifference(s2)).join(','), '1,4');
same('Set.isSubsetOf', new Set([2, 3]).isSubsetOf(s1), true);
same('Set.isSupersetOf', s1.isSupersetOf(new Set([2, 3])), true);
same('Set.isDisjointFrom', s1.isDisjointFrom(new Set([4, 5])), true);
throwsType('Set.union NaN size', function () { s1.union({ size: NaN, has: function () {}, keys: function () {} }); }, TypeError);
throwsType('Set.union negative size', function () { s1.union({ size: -1, has: function () {}, keys: function () {} }); }, RangeError);

// Now tamper with built-in prototypes and re-verify every feature!
String.prototype.indexOf = function () { throw new Error('tampered indexOf'); };
String.prototype.slice = function () { throw new Error('tampered slice'); };
Array.prototype.push = function () { throw new Error('tampered push'); };
Set.prototype.add = function () { throw new Error('tampered Set.add'); };
Set.prototype.has = function () { throw new Error('tampered Set.has'); };
Set.prototype.delete = function () { throw new Error('tampered Set.delete'); };
Set.prototype.forEach = function () { throw new Error('tampered Set.forEach'); };
Map.prototype.get = function () { throw new Error('tampered Map.get'); };
Map.prototype.set = function () { throw new Error('tampered Map.set'); };
Map.prototype.has = function () { throw new Error('tampered Map.has'); };
WeakMap.prototype.get = function () { throw new Error('tampered WeakMap.get'); };
WeakMap.prototype.set = function () { throw new Error('tampered WeakMap.set'); };
WeakMap.prototype.has = function () { throw new Error('tampered WeakMap.has'); };
var origPromiseResolve = Promise.resolve;
var origPromiseReject = Promise.reject;
Promise.resolve = function () { throw new Error('tampered Promise.resolve'); };
Promise.reject = function () { throw new Error('tampered Promise.reject'); };
BigInt.prototype.toString = function () { throw new Error('tampered BigInt.toString'); };

same('tampered anchor', 'x'.anchor('a"b'), '<a name="a&quot;b">x</a>');
same('tampered fromEntries', Object.fromEntries([['k', 9]]).k, 9);
same('tampered Object.groupBy', Object.groupBy([10, 11], function (x) { return x > 10 ? 'hi' : 'lo'; }).hi[0], 11);
same('tampered Map.groupBy', Map.groupBy([10], function () { return 'a'; }).size, 1);
same('tampered RegExp.escape', RegExp.escape('a.b'), '\\x61\\.b');
var m2 = new Map();
same('tampered Map.getOrInsert', m2.getOrInsert('x', 55), 55);
var wm2 = new WeakMap();
var wk2 = {};
same('tampered WeakMap.getOrInsert', wm2.getOrInsert(wk2, 66), 66);
same('tampered Math.sumPrecise', Math.sumPrecise([1e20, 0.25, -1e20]), 0.25);
var setLike = {
	size: 2,
	has: function (v) { return v === 2 || v === 3; },
	keys: function () {
		var arr = [2, 3, 4];
		var idx = 0;
		return { next: function () { return idx < arr.length ? { value: arr[idx++], done: false } : { value: undefined, done: true }; } };
	}
};
same('tampered Set.union', s1.union(setLike).size, 4);
same('tampered Set.intersection', s1.intersection(setLike).size, 2);

var ptTampered = Promise.try(function () { return 77; });
Promise.resolve = origPromiseResolve;
Promise.reject = origPromiseReject;

// Check Worker availability and Promise.try results.
Promise.all([
	pt1.then(function (v) { same('Promise.try value', v, 42); }),
	pt2.then(function () { check('Promise.try reject', false); }, function (e) { check('Promise.try reject type', e instanceof RangeError); }),
	ptTampered.then(function (v) { same('tampered Promise.try', v, 77); })
]).then(function () {
	if (typeof Worker !== 'function') {
		console.log('done');
		return;
	}
	var w = new Worker('worker.js');
	w.onmessage = function (ev) {
		same('worker prelude', ev.data, 'worker-ok');
		w.terminate();
		console.log('done');
	};
	w.onerror = function () {
		check('worker error', false, 'worker failed');
		console.log('done');
	};
});
</script>
HTML

output=$(timeout 120 "$browser" --run "$work/ecma.html" 2>&1)
ec=$?
if [ "$ec" -eq 0 ] && [ "$output" = "done" ]; then
	echo "PASS page"
else
	printf '%s\n' "$output"
	echo "FAIL page (exit $ec)"
	status=1
fi

output=$(BROWSER_WORKER=1 timeout 120 "$browser" --run "$work/ecma.html" 2>&1)
ec=$?
if [ "$ec" -eq 0 ] && [ "$output" = "done" ]; then
	echo "PASS page+worker"
else
	printf '%s\n' "$output"
	echo "FAIL page+worker (exit $ec)"
	status=1
fi

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
