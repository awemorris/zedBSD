#!/bin/sh
# Checks the steps a destructuring takes (js/compile_expr.c, vm/spread.c) on
# the Linux host with browser --js: a hole moves an iteration on without
# reading a value, and a property a destructuring assigns to is evaluated
# before the next value is taken (ECMA-262 13.15.5), with the interpreter
# alone, with the default compilers and with the optimizing one.
# Last line: browser-js-array-pattern-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-array-pattern-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-array-pattern}
name=browser-js-array-pattern-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# The script: it prints a FAIL line for what is wrong, and "done" at its end.
cat > "$work/array-pattern.js" <<'JS'
function same(what, got, want) { if (got !== want) print('FAIL ' + what + ': got ' + got + ', want ' + want); }
var L = [];
// An iterable of 0 .. n - 1 that records the protocol's calls and reads.
function mk(n) {
	var i = 0;
	return { [Symbol.iterator]() { return {
		next() { L.push('next'); const k = i++; return { get done() { L.push('done'); return k >= n; }, get value() { L.push('value' + k); return k; } }; },
		return() { L.push('return'); return {}; }
	}; } };
}
function steps(what, f, want) {
	var result;
	L.length = 0;
	try { result = f(); } catch (e) { result = 'throw ' + e; }
	same(what, L.join(' ') + ' => ' + JSON.stringify(result), want);
}

// A hole moves on without reading the value.
steps('mid', () => { const [p, , q] = mk(5); return [p, q]; }, 'next done value0 next done next done value2 return => [0,2]');
steps('head', () => { const [, q] = mk(5); return q; }, 'next done next done value1 return => 1');
steps('tail', () => { const [p, ,] = mk(5); return p; }, 'next done value0 next done return => 0');
steps('rest after hole', () => { const [, ...r] = mk(3); return r; }, 'next done next done value1 next done value2 next done => [1,2]');
steps('past the end', () => { const [, , , q] = mk(1); return String(q); }, 'next done next done => "undefined"');
steps('assignment', () => { let q; [, q] = mk(5); return q; }, 'next done next done value1 return => 1');
steps('parameter', () => (function ([, q]) { return q; })(mk(5)), 'next done next done value1 return => 1');
steps('for-of', () => { const o = []; for (const [, q] of [mk(3), mk(3)]) o.push(q); return o; }, 'next done next done value1 return next done next done value1 return => [1,1]');
steps('value getter not called', () => {
	const it = { [Symbol.iterator]() { return { next() { return { done: false, get value() { throw 1; } }; }, return() { L.push('return'); return {}; } }; } };
	const [,] = it;
	return 'ok';
}, 'return => "ok"');
steps('done getter throws', () => {
	const it = { [Symbol.iterator]() { return { next() { return { get done() { throw 2; } }; }, return() { L.push('return'); return {}; } }; } };
	const [,] = it;
	return 'ok';
}, ' => "throw 2"');

// The built-in iterators read the element in their next, as the standard says.
var array = [1, 2, 3];
Object.defineProperty(array, 0, { get() { L.push('get0'); return 9; } });
steps('array element getter', () => { const [, q] = array; return q; }, 'get0 => 2');
steps('string', () => { const [, q] = '\u{1F600}b'; return q; }, ' => "b"');

// The property assigned to is evaluated before the value is taken.
function target(o) { L.push('target'); return o; }
steps('member target', () => { const o = {}; [target(o).x] = mk(5); return o.x; }, 'target next done value0 return => 0');
steps('member target with a comma', () => { const o = {}; [(L.push('comma'), o).x] = mk(5); return o.x; }, 'comma next done value0 return => 0');
steps('two member targets', () => { const o = {}; [target(o).x, target(o).y] = mk(5); return [o.x, o.y]; }, 'target next done value0 target next done value1 return => [0,1]');
steps('computed key', () => { const o = {}; [o[(L.push('key'), 'k')]] = mk(1); return o.k; }, 'key next done value0 return => 0');
steps('rest target', () => { const o = {}; [, ...target(o).x] = mk(3); return o.x; }, 'next done target next done value1 next done value2 next done => [1,2]');
steps('default after the value', () => { const o = {}; [target(o).x = (L.push('default'), 7)] = mk(0); return o.x; }, 'target next done default => 7');
steps('default not taken', () => { const o = {}; [target(o).x = (L.push('default'), 7)] = mk(1); return o.x; }, 'target next done value0 return => 0');
steps('target throws', () => {
	const bad = () => { L.push('bad'); throw 5; };
	[bad().x] = mk(3);
}, 'bad return => "throw 5"');
steps('setter', () => { const o = { set x(v) { L.push('set' + v); } }; [o.x] = mk(2); return 1; }, 'next done value0 set0 return => 1');
steps('private target', () => {
	class C {
		#p;
		static run() { const o = new C(); [target(o).#p] = mk(3); return o.#p; }
	}
	return C.run();
}, 'target next done value0 return => 0');
steps('super target', () => {
	class A { set y(v) { L.push('set' + v); this.seen = v; } }
	class B extends A { m() { [super[(L.push('key'), 'y')]] = mk(2); return this.seen; } }
	return new B().m();
}, 'key next done value0 set0 return => 0');
steps('for-of head pattern', () => { const o = {}; for ([target(o).x] of [mk(2)]) ; return o.x; }, 'target next done value0 return => 0');

// An object pattern's targets too: the key, the target, then the property.
var source = { get a() { L.push('get a'); return 1; }, get b() { L.push('get b'); return 2; } };
steps('object member target', () => { const o = {}; ({ a: target(o).x } = source); return o.x; }, 'target get a => 1');
steps('object computed key and target', () => { const o = {}; ({ [(L.push('key'), 'a')]: target(o).x } = source); return o.x; }, 'key target get a => 1');
steps('object default', () => { const o = {}; ({ c: target(o).x = (L.push('default'), 3) } = source); return o.x; }, 'target default => 3');
steps('object rest target', () => { const o = {}; ({ a: target(o).y, ...target(o).x } = source); return [o.y, o.x]; }, 'target get a target get b => [1,{"b":2}]');

// A yield in a target stops before next, and the return of the generator closes the iteration.
steps('yield in target', () => {
	function* g() { [{}[yield]] = mk(2); }
	const it = g();
	it.next();
	L.push('stopped');
	it.return();
	return 1;
}, 'stopped return => 1');
steps('yield in default, return through a finally', () => {
	let x;
	function* g() { try { [x = yield] = [undefined]; L.push('after'); } finally { L.push('finally'); } }
	const it = g();
	it.next();
	L.push('stopped');
	const r = it.return(7);
	return [r.value, r.done];
}, 'stopped finally => [7,true]');
steps('yield in a nested target, return runs return() and the finally', () => {
	function* g() { try { [[{}[yield]]] = [mk(1)]; } finally { L.push('finally'); } }
	const it = g();
	it.next();
	it.return();
	return 1;
}, 'return finally => 1');
steps('return() that gives no object, at a yield', () => {
	const iterable = { [Symbol.iterator]() { return { next() { return { done: false }; }, return() { return 1; } }; } };
	function* g() { [{}[yield]] = iterable; }
	const it = g();
	it.next();
	try {
		it.return();
	} catch (e) {
		return e.constructor.name;
	}
	return 'none';
}, ' => "TypeError"');
steps('next goes on after a yield in a target', () => {
	const o = {};
	function* g() { [o[yield], o.z] = mk(2); }
	const it = g();
	it.next();
	it.next('y');
	return [o.y, o.z];
}, 'next done value0 next done value1 return => [0,1]');

// Names are unchanged.
steps('names', () => { let a, b; [a, b] = mk(2); return [a, b]; }, 'next done value0 next done value1 return => [0,1]');

// Many times, so that every compiler of the engine meets it.
function swap(n) {
	var a = 0, b = 1, o = { x: 0, y: 1 }, i;
	for (i = 0; i < n; i++) {
		[a, b] = [b, a];
		[o.x, o.y] = [o.y, o.x];
		[, o.z] = [a, b];
	}
	return a + ',' + b + ',' + o.x + ',' + o.y + ',' + o.z;
}
same('many times', swap(100001), '1,0,1,0,0');
print('done');
JS

# The interpreter alone, then the default, then the optimizing compiler.
for jit in 0 default 2; do
	if [ "$jit" = default ]; then
		output=$(unset BROWSER_JIT; timeout 300 "$browser" --js "$work/array-pattern.js" 2>&1)
	else
		output=$(BROWSER_JIT=$jit timeout 300 "$browser" --js "$work/array-pattern.js" 2>&1)
	fi
	code=$?
	if [ "$code" -eq 0 ] && [ "$output" = done ]; then
		echo "PASS array-pattern jit $jit"
	else
		printf '%s\n' "$output" | head -40
		echo "FAIL array-pattern jit $jit (exit $code)"
		status=1
	fi
done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
