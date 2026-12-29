#!/bin/sh
# Checks delete on objects of many properties (vm/shape.c, vm/object.c) on the
# Linux host with browser --js: the shapes and the memory it takes stay small,
# and the object means the same, with the just-in-time compilers and without.
# Last line: browser-js-shape-delete-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-shape-delete-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-shape-delete}
name=browser-js-shape-delete-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# Runs one script: it must print no FAIL line, reach its last line "done" and exit 0.
run() {
	output=$(timeout 600 "$browser" --js "$2" 2>&1)
	code=$?
	printf '%s\n' "$output"
	if [ "$code" -eq 0 ] &&
	    ! printf '%s\n' "$output" | grep -q '^FAIL' &&
	    printf '%s\n' "$output" | grep -qx 'done'; then
		echo "PASS $1"
	else
		echo "FAIL $1 (exit $code)"
		status=1
	fi
}

# What every script starts with.
cat > "$work/common.js" <<'JS'
function check(what, ok, detail) { if (!ok) print('FAIL ' + what + (detail === undefined ? '' : ': ' + detail)); }
function same(what, got, want) { check(what, got === want, 'got ' + String(got) + ', want ' + String(want)); }

// Every bound is in bytes, for a heap need not count its cells.  A shape is a cell of 80 bytes on a machine of 64-bit
// pointers, and a short key a string of 40 bytes, 48 in a heap that rounds it up.
var SHAPE = 80, KEY = 48;
JS

# Deleting every property from the first: few cells (not one shape for each key after each one), and a small heap.
cat "$work/common.js" - > "$work/all.js" <<'JS'
var n = 6000, o = {}, i, before, after;
for (i = 0; i < n; i++) o['k' + i] = i;
gc(); before = heapstats();
for (i = 0; i < n; i++) delete o['k' + i];
gc(); after = heapstats();
same('no key left', Object.keys(o).length, 0);
check('below 4 shapes a key added', after.live_bytes - before.live_bytes < 4 * SHAPE * n, after.live_bytes - before.live_bytes);
check('heap below a hundredth of the limit', after.live_bytes < 1073741824 / 100, after.live_bytes);
print('bytes added ' + (after.live_bytes - before.live_bytes) + ', live bytes ' + after.live_bytes);
print('done');
JS
began=$(date +%s%3N)
run delete-all "$work/all.js"
ended=$(date +%s%3N)
echo "delete-all took $((ended - began)) ms"

# How the heap grows with adding and deleting by turns: the same key, a new key deleted at once, and a new key
# with the oldest one deleted.
cat "$work/common.js" - > "$work/growth.js" <<'JS'
function grow(size, n, mode) {
	var o = {}, i, before, added;
	for (i = 0; i < size; i++) o['b' + i] = i;
	gc(); before = heapstats().live_bytes;
	for (i = 0; i < n; i++) {
		if (mode === 'same') {
			o.x = 1;
			delete o.x;
		} else if (mode === 'last') {
			o['u' + size + '_' + i] = 1;
			delete o['u' + size + '_' + i];
		} else {
			o['q' + size + '_' + i] = 1;
			delete o[i < size ? 'b' + i : 'q' + size + '_' + (i - size)];
		}
	}
	gc(); added = heapstats().live_bytes - before;
	print(mode + ' size ' + size + ', ' + n + ' turns: ' + added + ' bytes');
	same(mode + ' ' + size + ' keys', Object.keys(o).length, size);
	if (mode === 'oldest') {
		same(mode + ' ' + size + ' newest', o['q' + size + '_' + (n - 1)], 1);
		same(mode + ' ' + size + ' first kept', o['q' + size + '_' + (n - size)], 1);
		same(mode + ' ' + size + ' last deleted', o['q' + size + '_' + (n - size - 1)], undefined);
	}
	return added;
}
[8, 100].forEach(function (size) {
	// The shape with the key and the one without it are made once, and found again.
	check('same key makes nothing ' + size, grow(size, 100000, 'same') < 10 * SHAPE);

	// A turn leaves its key and the shape that has it, and not a second shape.
	check('a key deleted at once ' + size, grow(size, 100000, 'last') / 100000 < SHAPE + KEY + SHAPE / 4);
});

// A large object does not make the shapes of its hundred keys again at each turn (8000 bytes), but few.
check('oldest key deleted 100', grow(100, 100000, 'oldest') / 100000 < 5 * SHAPE + KEY);

// A small one does: a shape for each of its eight keys, one more on the way, and the new key.
var small = grow(8, 10000, 'oldest') / 10000;
check('a small object still makes its path again', small > 8 * SHAPE + KEY && small < 10 * SHAPE + KEY, small);
print('done');
JS
run growth "$work/growth.js"

# What the object means after deletes, plain and with a collection at every allocation.
cat "$work/common.js" - > "$work/meaning.body" <<'JS'
var gone = [10, 11, 12, 20, 30];
function make() {
	var o = {}, i;
	for (i = 0; i < 40; i++) o['k' + i] = { n: i };
	return o;
}
function left() {
	var want = [], i;
	for (i = 0; i < 40; i++) if (gone.indexOf(i) < 0) want.push('k' + i);
	return want;
}
function holed() {
	var o = make();
	gone.forEach(function (i) { delete o['k' + i]; });
	return o;
}
function order(what, o, want) {
	var seen = [], k;
	for (k in o) seen.push(k);
	same(what + ' keys', Object.keys(o).join(), want.join());
	same(what + ' names', Object.getOwnPropertyNames(o).join(), want.join());
	same(what + ' for-in', seen.join(), want.join());
	same(what + ' json', Object.keys(JSON.parse(JSON.stringify(o))).join(), want.join());
}
function values(what, o, want) {
	want.forEach(function (k) {
		check(what + ' value ' + k, o[k] !== undefined && o[k].n === Number(k.slice(1)), o[k]);
		check(what + ' in ' + k, k in o && o.hasOwnProperty(k));
	});
}
function absent(what, o, keys) {
	keys.forEach(function (k) {
		check(what + ' gone ' + k, o[k] === undefined && !(k in o) && !o.hasOwnProperty(k));
	});
}
function meaning() {
	var want, o, copy, d, sym;
	var goneKeys = gone.map(function (i) { return 'k' + i; });

	o = holed();
	want = left();
	order('holed', o, want);
	values('holed', o, want);
	absent('holed', o, goneKeys);

	o.k11 = { n: 11 };
	o.k30 = { n: 30 };
	want = want.concat(['k11', 'k30']);
	order('added again', o, want);
	values('added again', o, want);

	// A key after the deleted ones: its slot moves when the path is made again.
	o = holed();
	want = left();
	Object.defineProperty(o, 'k35', { enumerable: false, value: { n: 3500 } });
	same('redefined value', o.k35.n, 3500);
	d = Object.getOwnPropertyDescriptor(o, 'k35');
	check('redefined attributes', d.enumerable === false && d.writable === true && d.configurable === true);
	same('redefined names', Object.getOwnPropertyNames(o).join(), want.join());
	same('redefined keys', Object.keys(o).join(), want.filter(function (k) { return k !== 'k35'; }).join());
	values('redefined others', o, want.filter(function (k) { return k !== 'k35'; }));

	o = holed();
	Object.freeze(o);
	order('frozen', o, left());
	values('frozen', o, left());
	check('frozen', Object.isFrozen(o));
	d = Object.getOwnPropertyDescriptor(o, 'k39');
	check('frozen descriptor', !d.writable && !d.configurable && d.enumerable);
	same('frozen delete', delete o.k39, false);
	same('frozen kept', o.k39.n, 39);

	o = holed();
	Object.seal(o);
	order('sealed', o, left());
	values('sealed', o, left());
	d = Object.getOwnPropertyDescriptor(o, 'k39');
	check('sealed descriptor', d.writable && !d.configurable && d.enumerable);

	o = holed();
	copy = Object.assign({}, o);
	order('assigned', copy, left());
	values('assigned', copy, left());
	copy = { ...o };
	order('spread', copy, left());
	values('spread', copy, left());

	o = make();
	sym = Symbol('s');
	o[sym] = { n: 100 };
	Object.defineProperty(o, 'acc', { get: function () { return 77; }, configurable: true, enumerable: true });
	o.k40 = { n: 40 };
	o.k41 = { n: 41 };
	delete o[sym];
	delete o.acc;
	check('symbol gone', !(sym in o) && o[sym] === undefined && Object.getOwnPropertySymbols(o).length === 0);
	check('accessor gone', !('acc' in o) && o.acc === undefined);
	same('after symbol and accessor', o.k41.n, 41);
	o[sym] = { n: 101 };
	same('symbol again', o[sym].n, 101);
	same('symbol listed', Object.getOwnPropertySymbols(o).length, 1);
}
JS
{ cat "$work/meaning.body"; printf 'meaning();\nprint("done");\n'; } > "$work/meaning.js"
{ cat "$work/meaning.body"; printf 'gcstress(true);\nmeaning();\ngcstress(false);\nprint("done");\n'; } > "$work/meaning-stress.js"
run meaning "$work/meaning.js"
run meaning-gcstress "$work/meaning-stress.js"

# Adds, deletes and redefinitions at random against a model of the key order, plain and under the stress.
cat "$work/common.js" - > "$work/random.body" <<'JS'
function random(turns, every) {
	var seed = 4321, o = {}, order = [], value = {}, hidden = {}, i, k, what, turn;
	function next(n) {
		seed = (seed * 75 + 74) % 65537;
		return seed % n;
	}
	function put(k, v) {
		if (value[k] === undefined) {
			order.push(k);
			hidden[k] = false;
		}
		value[k] = v;
		o[k] = { n: v };
	}
	function verify(turn) {
		same('order at ' + turn, Object.getOwnPropertyNames(o).join(), order.join());
		same('enumerable at ' + turn, Object.keys(o).join(), order.filter(function (k) { return !hidden[k]; }).join());
		order.forEach(function (k) {
			check('value ' + k + ' at ' + turn, o[k] !== undefined && o[k].n === value[k]);
		});
	}
	for (i = 0; i < 60; i++) put('x' + i, i);
	for (turn = 0; turn < turns; turn++) {
		k = 'x' + next(90);
		what = next(10);
		if (what < 5) {
			delete o[k];
			check('deleted ' + k + ' at ' + turn, !(k in o) && o[k] === undefined);
			i = order.indexOf(k);
			if (i >= 0) order.splice(i, 1);
			value[k] = undefined;
		} else if (what < 9) {
			put(k, turn);
		} else if (value[k] !== undefined) {
			hidden[k] = !hidden[k];
			value[k] = turn;
			Object.defineProperty(o, k, { enumerable: !hidden[k], value: { n: turn } });
		}
		if (turn % every === 0) verify(turn);
	}
	verify(turns);
}
JS
{ cat "$work/random.body"; printf 'random(20000, 37);\nprint("done");\n'; } > "$work/random.js"
{ cat "$work/random.body"; printf 'gcstress(true);\nrandom(600, 29);\ngcstress(false);\nprint("done");\n'; } > "$work/random-stress.js"
run random "$work/random.js"
run random-gcstress "$work/random-stress.js"

# The inline caches (and the code compiled from them) after a delete.
cat "$work/common.js" - > "$work/cache.js" <<'JS'
function make(n) {
	var o = {}, i;
	for (i = 0; i < n; i++) o['k' + i] = i;
	return o;
}
function read(o) { return o.k5; }
function write(o, v) { o.k7 = v; }
function sum(o) {
	var total = 0, i;
	for (i = 0; i < 100000; i++) total += read(o);
	return total;
}
var o = make(40), i, a, b, t, proto, child, threw;
same('warm read', sum(o), 500000);
delete o.k5;
for (i = 0; i < 100000; i++) if (read(o) !== undefined) break;
same('read after delete', i, 100000);
o.k5 = 50;
same('read after adding again', read(o), 50);
for (i = 0; i < 100000; i++) write(o, i);
same('warm write', o.k7, 99999);
delete o.k7;
check('written key gone', !('k7' in o));
write(o, 123);
same('write after delete', o.k7, 123);
same('write adds at the end', Object.keys(o).slice(-2).join(), 'k5,k7');

a = make(40);
b = make(40);
sum(a);
delete a.k3;
delete b.k3;
same('shared shape read', read(a) + read(b), 10);
delete a.k5;
same('one of two', read(a), undefined);
same('the other', read(b), 5);
same('after it', a.k39 + b.k39, 78);

proto = make(40);
child = Object.create(proto);
same('warm prototype read', sum(child), 500000);
delete proto.k5;
same('prototype delete', read(child), undefined);
proto.k5 = 'again';
same('prototype added again', read(child), 'again');
child.k5 = 9;
same('own over prototype', read(child), 9);
delete child.k5;
same('own deleted', read(child), 'again');

class Base { constructor(x) { return x; } }
class Adds extends Base { zz = 42; yy = 43; }
for (i = 0; i < 3000; i++) {
	t = make(40);
	delete t.k3;
	new Adds(t);
	if (t.zz !== 42 || t.yy !== 43 || t.k39 !== 39 || t.k4 !== 4 || t.k3 !== undefined) break;
}
same('fields added to an object with a deleted key', i, 3000);

for (i = 0; i < 40; i++) globalThis['g' + i] = i;
function g() { return g39; }
function setg(v) { g20 = v; }
function total() {
	var sum = 0, i;
	for (i = 0; i < 100000; i++) sum += g();
	return sum;
}
for (i = 0; i < 100000; i++) setg(i);
same('warm global', total(), 3900000);
delete globalThis.g2;
same('global after deleting another', total(), 3900000);
delete globalThis.g39;
threw = false;
try { g(); } catch (e) { threw = e instanceof ReferenceError; }
check('deleted global is not defined', threw);
globalThis.g39 = 2;
same('global added again', g(), 2);
delete globalThis.g20;
setg(7);
same('global written after delete', globalThis.g20, 7);
print('done');
JS
# The interpreter alone, then the baseline compiler, then the optimizing one.
BROWSER_JIT=0
export BROWSER_JIT
run cache-interpreter "$work/cache.js"
BROWSER_JIT=1
run cache-jit-baseline "$work/cache.js"
BROWSER_JIT=2
run cache-jit-optimizing "$work/cache.js"
unset BROWSER_JIT

# An array's named properties, its length and the index keys kept in slots.
cat "$work/common.js" - > "$work/array.body" <<'JS'
function array() {
	var a = [1, 2, 3], i;
	for (i = 0; i < 40; i++) a['p' + i] = i;
	delete a.p3;
	delete a.p20;
	same('length', a.length, 3);
	a.push(4);
	same('pushed', a.length, 4);
	same('pushed value', a[3], 4);
	same('named', a.p39, 39);
	a.length = 0;
	same('emptied', a.length, 0);
	same('element gone', a[0], undefined);
	same('names kept', Object.keys(a).length, 38);
	a.push(7);
	same('pushed again', a.length, 1);
	a[100000] = 1;
	a[200000] = 2;
	same('sparse length', a.length, 200001);
	delete a.p10;
	a.length = 5;
	same('sparse gone', a[100000], undefined);
	same('cut length', a.length, 5);
	same('named after cut', a.p39, 39);
	same('index keys after cut', Object.keys(a)[0], '0');
	same('keys after cut', Object.keys(a).length, 38);
}
JS
{ cat "$work/array.body"; printf 'array();\ngcstress(true);\narray();\ngcstress(false);\nprint("done");\n'; } > "$work/array.js"
run array "$work/array.js"

# A new key deleted at once from a large object, again and again: the process grows by little (a shape made this
# way takes no table of its own).
for turns in 0 1000; do
	cat "$work/common.js" - > "$work/large-$turns.js" <<JS
var o = {}, i;
for (i = 0; i < 10000; i++) o['b' + i] = i;
for (i = 0; i < $turns; i++) {
	o['u' + i] = 1;
	delete o['u' + i];
}
same('keys', Object.keys(o).length, 10000);
print('done');
JS
done
if [ -x /usr/bin/time ]; then
	for turns in 0 1000; do
		output=$(/usr/bin/time -f %M -o "$work/large-$turns.rss" timeout 600 "$browser" --js "$work/large-$turns.js" 2>&1)
		code=$?
		if [ "$code" -ne 0 ] || [ "$output" != done ]; then
			echo "FAIL large-$turns (exit $code): $output"
			status=1
		fi
	done
	before=$(tail -n 1 "$work/large-0.rss")
	after=$(tail -n 1 "$work/large-1000.rss")
	echo "large object: $before KiB without the turns, $after KiB with them"
	if [ "$((after - before))" -lt 65536 ]; then
		echo "PASS large-memory"
	else
		echo "FAIL large-memory"
		status=1
	fi
else
	echo "large-memory not run: no /usr/bin/time"
fi

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
