#!/bin/sh
# Checks Object.freeze and Object.seal on objects of many properties (js/builtin_object.c, vm/object.c) on the Linux
# host with browser --js: the layouts (shapes) they make are in proportion to the properties, and the object means the
# same as when each property is changed by itself, with the just-in-time compilers and without, and with a collector
# that moves what it can.
# Last line: browser-js-integrity-shapes-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-integrity-shapes-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-integrity-shapes}
name=browser-js-integrity-shapes-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)
status=0

# Runs one script with the settings given after it: no FAIL line, "done" as the last line and exit 0.
run() {
	case_name=$1
	script=$2
	shift 2
	output=$(env "$@" timeout 600 "$browser" --js "$script" 2>&1)
	code=$?
	printf '%s\n' "$output" | grep -v -x done | head -n 20
	if [ "$code" -eq 0 ] &&
	    ! printf '%s\n' "$output" | grep -q '^FAIL' &&
	    printf '%s\n' "$output" | grep -qx 'done'; then
		echo "PASS $case_name"
	else
		echo "FAIL $case_name (exit $code)"
		status=1
	fi
}

# What every script starts with.
cat > "$work/common.js" <<'JS'
function check(what, ok, detail) { if (!ok) print('FAIL ' + what + (detail === undefined ? '' : ': ' + detail)); }
function same(what, got, want) { check(what, got === want, 'got ' + String(got) + ', want ' + String(want)); }
function throws(what, kind, f) { var e; try { f(); } catch (x) { e = x; } check(what, e instanceof kind, e); }
JS

# The bytes the change itself adds, read before a collection: every shape made is there still, used or not.
cat "$work/common.js" - > "$work/growth.js" <<'JS'
// A shape takes 80 bytes on a machine of 64-bit pointers, and an accessor changed a new pair.
var SHAPE = 80, N = 3200;
function measure(what, make, change) {
	var o = make(), before, added;
	gc();
	before = heapstats().live_bytes;
	change(o);
	added = heapstats().live_bytes - before;
	print(what + ': ' + added + ' bytes');
	check(what, added < 4 * SHAPE * N, added);
}
function data() { var o = {}, i; for (i = 0; i < N; i++) o['k' + i] = i; return o; }
function accessors() {
	var o = {}, i;
	for (i = 0; i < N; i++) Object.defineProperty(o, 'k' + i, { get: accessors, enumerable: true, configurable: true });
	return o;
}
function mixed() { var o = data(), i; for (i = 0; i < 100; i++) { o[i] = i; o[Symbol('s' + i)] = i; } return o; }
function statics() { return Object.assign(function f() {}, data()); }
measure('freeze data', data, Object.freeze);
measure('seal data', data, Object.seal);
measure('freeze accessors', accessors, Object.freeze);
measure('seal accessors', accessors, Object.seal);
measure('freeze mixed', mixed, Object.freeze);
measure('seal a function', statics, Object.seal);
measure('freeze through Reflect', data, function (o) { Reflect.apply(Object.freeze, null, [o]); });
print('done');
JS
run growth "$work/growth.js" BROWSER_JIT=0

# What the object means afterwards, against a second one changed a property at a time.
cat "$work/common.js" - > "$work/meaning.js" <<'JS'
function slow(o, frozen) {
	Object.preventExtensions(o);
	Reflect.ownKeys(o).forEach(function (k) {
		var d = Reflect.getOwnPropertyDescriptor(o, k);
		d.configurable = false;
		if (frozen && 'value' in d) d.writable = false;
		Object.defineProperty(o, k, d);
	});
	return o;
}
function describe(o) {
	return Reflect.ownKeys(o).map(function (k) {
		var d = Object.getOwnPropertyDescriptor(o, k);
		return String(k) + ('value' in d ? '=' + String(d.value) + ',' + d.writable : ' get ' + String(d.get) + ' set ' + String(d.set)) +
		    ',' + d.enumerable + ',' + d.configurable;
	}).join(';') + ' ' + Object.isExtensible(o) + Object.isSealed(o) + Object.isFrozen(o);
}
var symbol = Symbol('s'), made = {
	empty: function () { return {}; },
	no_prototype: function () { return Object.assign(Object.create(null), { a: 1, b: 2 }); },
	plain: function () { return { a: 1, b: 'two', c: null, d: undefined, e: 1.5, f: symbol }; },
	symbols: function () { var o = { a: 1 }; o[symbol] = 2; o.b = 3; o[Symbol.iterator] = 4; return o; },
	indices: function () { var o = { 2: 'x', 0: 'y', z: 1, 4000000000: 5, 99999: 2 }; o[7] = 3; return o; },
	accessors: function () { return { a: 1, get b() { return 2; }, set c(v) {}, get d() { return 1; }, set d(v) {}, e: 5 }; },
	partly: function () {
		return Object.defineProperties({ a: 1, b: 2, c: 3 }, { b: { writable: false }, c: { configurable: false }, d: { value: 4 },
		    e: { get: undefined, enumerable: true }, f: { value: 5, writable: true } });
	},
	sealed: function () { return Object.seal({ a: 1, get b() { return 2; } }); },
	frozen: function () { return Object.freeze({ a: 1, get b() { return 2; } }); },
	deleted: function () { var o = {}, i; for (i = 0; i < 50; i++) o['k' + i] = i; for (i = 3; i < 20; i++) delete o['k' + i]; o.k5 = 'again'; return o; },
	array: function () { var a = [1, , 3]; a.name = 'n'; a.more = 2; return a; },
	sparse: function () { var a = []; a[100000] = 1; a.x = 2; Object.defineProperty(a, 3, { value: 1, configurable: true }); return a; },
	func: function () { var f = function named(a, b) {}; f.extra = 1; return f; },
	classes: function () { return class A { static x = 1; static get y() { return 1; } static m() {} }; },
	instance: function () { return new (class { a = 1; get b() { return 1; } })(); },
	prototype: function () { return (class { m() {} get b() { return 1; } }).prototype; },
	error: function () { var e = new Error('m'); e.extra = 1; delete e.stack; return e; },
	regexp: function () { var r = /a/g; r.extra = 1; return r; },
	map: function () { var m = new Map([[1, 2]]); m.extra = 1; return m; },
	string: function () { var s = new String('ab'); s.extra = 1; return s; },
	arguments: function () { return (function (a, b) { arguments.extra = 1; return arguments; })(1, 2); },
	bound: function () { var f = (function g(a) {}).bind(null); f.extra = 1; return f; },
	no_elements: function () { var t = new Uint8Array(0); t.extra = 1; return t; }
};
Object.keys(made).forEach(function (what) {
	same('seal ' + what, describe(Object.seal(made[what]())), describe(slow(made[what](), false)));
	same('freeze ' + what, describe(Object.freeze(made[what]())), describe(slow(made[what](), true)));
	same('freeze after seal ' + what, describe(Object.freeze(Object.seal(made[what]()))), describe(slow(made[what](), true)));
	var o = made[what]();
	check('the same object ' + what, Object.freeze(o) === o);
	same('frozen ' + what, Object.isFrozen(o), true);
});

// A private field is no property: it still takes a value, and a new one.
class Counter { #count = 0; shown = 1; #own() { return 7; } step() { return ++this.#count; } own() { return this.#own(); } static has(o) { return #count in o; } }
var counter = Object.freeze(new Counter());
same('private field', counter.step() + counter.step(), 3);
same('private method', counter.own(), 7);
same('private name', Counter.has(counter), true);
throws('public field', TypeError, function () { 'use strict'; counter.shown = 2; });

// The value stays the one it was, and may still be changed in a sealed object.
var sealed = Object.seal({ a: 1, b: { c: 2 } });
sealed.a = 5; sealed.b.c = 6; sealed.d = 7;
same('sealed', JSON.stringify(sealed), '{"a":5,"b":{"c":6}}');
same('sealed delete', delete sealed.a, false);

// Objects of one layout part when one of them is frozen, and share the layout when both are.
function pair(x) { return { a: x, b: x + 1, c: x + 2 }; }
var first = pair(1), second = pair(10);
Object.freeze(first);
second.a = 11; second.d = 1; first.a = 2;
same('the frozen one', JSON.stringify(first), '{"a":1,"b":2,"c":3}');
same('the other one', JSON.stringify(second), '{"a":11,"b":11,"c":12,"d":1}');

// A typed array of elements is refused, and its properties keep their attributes.
var typed = new Uint8Array(2);
typed.extra = 1;
throws('freeze typed array', TypeError, function () { Object.freeze(typed); });
same('typed array property', JSON.stringify(Object.getOwnPropertyDescriptor(typed, 'extra')),
    '{"value":1,"writable":true,"enumerable":true,"configurable":true}');

// A Proxy sees each key by itself, in the order of the language.
var log = [], proxy = new Proxy({ b: 1, a: 2 }, {
	preventExtensions(t) { log.push('prevent'); return Reflect.preventExtensions(t); },
	ownKeys(t) { log.push('keys'); return Reflect.ownKeys(t); },
	getOwnPropertyDescriptor(t, k) { log.push('get ' + k); return Reflect.getOwnPropertyDescriptor(t, k); },
	defineProperty(t, k, d) { log.push('define ' + k + JSON.stringify(d)); return Reflect.defineProperty(t, k, d); }
});
Object.freeze(proxy);
same('proxy', log.join(' '), 'prevent keys get b define b{"writable":false,"configurable":false} get a define a{"writable":false,"configurable":false}');

// The mapped arguments no longer follow the parameters.
same('arguments', (function (a) { Object.freeze(arguments); a = 2; return arguments[0]; })(1), 1);

// An error's stack names the function by where it was made, its default name being the default one still.
var holder = { inferred: function () { return new Error('m'); } };
Object.freeze(holder.inferred);
check('name in the stack', String(holder.inferred().stack).indexOf('inferred') >= 0);
print('done');
JS
run meaning "$work/meaning.js" BROWSER_JIT=0
run meaning-moving "$work/meaning.js" BROWSER_JIT=0 VM_GC_MOVE=1 VM_GC_BODIES=1 VM_GC_VERIFY=1
run meaning-compiled "$work/meaning.js" BROWSER_JIT=2 BROWSER_JIT_BASELINE=1 BROWSER_JIT_OPT=2 BROWSER_JIT_SEAL_BYTES=0

# Code that has written to an object, or added to one, by its layout before the object or its prototype was frozen.
cat "$work/common.js" - > "$work/hot.js" <<'JS'
function make(x) { return { a: x, b: x, c: x }; }
function write(o, v) { o.b = v; }
function writeStrict(o, v) { 'use strict'; o.b = v; }
function read(o) { return o.b; }
function Base() { this.own = 1; }
Base.prototype.shared = 1;
Base.prototype.other = 2;
function add(o, v) { o.shared = v; }
function addStrict(o, v) { 'use strict'; o.shared = v; }
var i, o = make(0), refused = 0, kept = make(0), instance, late;
for (i = 0; i < 20000; i++) {
	if (i === 15000) Object.freeze(o);
	write(o, i); write(kept, i);
	try { writeStrict(o, i); } catch (e) { refused++; }
	if (read(o) !== (i < 15000 ? i : 14999)) { check('frozen value', false, i + ' ' + read(o)); break; }
	if (read(kept) !== i) { check('value of the other', false, i + ' ' + read(kept)); break; }
}
same('refused writes', refused, 5000);
refused = 0;
for (i = 0; i < 20000; i++) {
	if (i === 15000) Object.freeze(Base.prototype);
	instance = new Base(); late = new Base();
	add(instance, i);
	try { addStrict(late, i); } catch (e) { refused++; }
	if (instance.shared !== (i < 15000 ? i : 1)) { check('added over a frozen prototype', false, i + ' ' + instance.shared); break; }
}
same('refused additions', refused, 5000);

// The same assignment to children of a prototype, warmed before it is sealed (they still take the value) or frozen (they refuse it).
[['seal', Object.seal, true], ['freeze', Object.freeze, false]].forEach(function (way) {
	var proto = { shared: 1, other: 2 }, turn, child, strictChild, error, kind = way[0], open;
	var assign = new Function('o', 'v', 'o.shared = v; /* ' + kind + ' */');
	var assignStrict = new Function('o', 'v', '"use strict"; o.shared = v; /* ' + kind + ' */');
	for (turn = 0; turn < 20000; turn++) {
		if (turn === 15000) way[1](proto);
		open = way[2] || turn < 15000;
		child = Object.create(proto); strictChild = Object.create(proto);
		error = undefined;
		assign(child, turn);
		try { assignStrict(strictChild, turn); } catch (e) { error = e; }
		if (child.shared !== (open ? turn : 1) || Object.hasOwn(child, 'shared') !== open ||
		    strictChild.shared !== (open ? turn : 1) || Object.hasOwn(strictChild, 'shared') !== open ||
		    (open ? error !== undefined : !(error instanceof TypeError)) || proto.shared !== 1) {
			check('child of a prototype to ' + kind, false, turn + ' ' + child.shared + ' ' + strictChild.shared + ' ' + error);
			break;
		}
	}
});

// A loop that freezes the object it writes to.
function loop(o) { var j; for (j = 0; j < 30000; j++) { if (j === 20000) Object.freeze(o); o.b = j; } return o.b; }
same('frozen within the loop', loop(make(0)), 19999);

// A call of a method by the layout, and the value it reads, after the freeze.
var service = { n: 3, get() { return this.n; } };
function call(s) { return s.get(); }
for (i = 0; i < 20000; i++) { if (i === 10000) Object.freeze(service); if (call(service) !== 3) { check('method', false, i); break; } }
print('done');
JS
run hot-interpreter "$work/hot.js" BROWSER_JIT=0
run hot-baseline "$work/hot.js" BROWSER_JIT=1 BROWSER_JIT_BASELINE=1 BROWSER_JIT_SEAL_BYTES=0
run hot-optimizing "$work/hot.js" BROWSER_JIT=2 BROWSER_JIT_BASELINE=1 BROWSER_JIT_OPT=2 BROWSER_JIT_SEAL_BYTES=0
run hot-moving "$work/hot.js" VM_GC_MOVE=256 VM_GC_BODIES=64 VM_GC_VERIFY=1

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
