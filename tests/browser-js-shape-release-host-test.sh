#!/bin/sh
# Checks on the Linux host that the layouts (shapes, vm/shape.c) no object has
# any more are freed: the heap does not grow by objects of ever new layouts,
# and neither an inline cache, compiled or not, nor a transition nor a key
# table takes a shape made later for one that was freed.
# VM_GC_BODIES=1 frees them as early as it may be done; a browser built with
# the address sanitizer also sees a use of what a shape had outside the heap.
# BROWSER_SANITIZED=1 leaves out the bounds of the process's memory.
# Last line: browser-js-shape-release-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-shape-release-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-shape-release}
name=browser-js-shape-release-host-test
sanitized=${BROWSER_SANITIZED:-0}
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
var seed = 2463534242;
function next(n) { seed ^= seed << 13; seed ^= seed >>> 17; seed ^= seed << 5; return (seed >>> 8) % n; }
JS

# The bytes that objects of ever new layouts leave.  A shape takes 80 bytes, and a key its string, which stays.
cat "$work/common.js" - > "$work/growth.js" <<'JS'
var names = [], o, i, k, before, added, KEY = 64;
for (i = 0; i < 400; i++) names.push('p' + i);
function begin() { gc(); before = heapstats().live_bytes; }
function end(what, most) {
	o = null;
	gc();
	added = heapstats().live_bytes - before;
	print(what + ': ' + added + ' bytes');
	check(what, added < most, added);
}

// Objects given up, whose keys are known but come in another order each time.
begin();
for (i = 0; i < 10000; i++) {
	o = {};
	for (k = 0; k < 10; k++) o[names[next(400)]] = k;
}
end('known keys in new orders', 65536);

// Objects given up with keys of their own.
begin();
for (i = 0; i < 1000; i++) {
	o = {};
	for (k = 0; k < 10; k++) o['own' + i + '_' + k] = k;
}
end('new keys', 10000 * KEY);

// One object that stays, and is given and loses keys.
begin();
o = { fixed: 1 };
for (i = 0; i < 100000; i++) {
	k = names[next(30)];
	if (k in o) delete o[k];
	else o[k] = i;
}
same('the key that stays', o.fixed, 1);
end('keys added and deleted', 65536);
begin();
o = { fixed: 1 };
for (i = 0; i < 10000; i++) {
	o['once' + i] = i;
	delete o['once' + i];
}
end('new keys added and deleted', 10000 * KEY);
print('done');
JS
run growth "$work/growth.js" VM_GC_MOVE=0

# The inline caches.  Each function is warmed with an object of a layout of its own, which goes, and is then called with
# an object of another layout, whose shape may be where the first one was.
cat "$work/common.js" - > "$work/cache.js" <<'JS'
var COUNT = 40, names = ['a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j'];
var strict = '"use strict"; ';

// An object with x among some of the names, in a new order, or without it.
function layout(value, with_x) {
	var o = {}, pool = names.slice(), count = 1 + next(names.length - 1), at = next(count), i;
	for (i = 0; i < count; i++) {
		if (with_x && i === at) o.x = value;
		o[pool.splice(next(pool.length), 1)[0]] = -1;
	}
	return o;
}
function others(o) {
	return Object.keys(o).every(function (k) { return k === 'x' || o[k] === -1; });
}
function made(body) {
	var list = [], i;
	for (i = 0; i < COUNT; i++) list.push(new Function('o', 'v', body + '/* ' + i + ' */'));
	return list;
}
function round(list, warm, prepare, verify) {
	var objects = [], i;
	list.forEach(function (f, i) { warm(f, i); warm(f, i); });
	gc();
	for (i = 0; i < COUNT; i++) objects.push(prepare(i));
	list.forEach(function (f, i) { verify(f, objects[i], i); });
}
var rounds = ROUNDS, turn;
var gets = made('return o.x'), firsts = made('return o.x'), seconds = made('return o.x');
var puts = made('o.x = v'), strict_puts = made(strict + 'o.x = v');
var calls = made('return o.x()'), adds = [], stays, i;
class Base { constructor(o) { return o; } }
for (i = 0; i < COUNT; i++) adds.push(new Function('Base', 'return class extends Base { x = 7; }')(Base));
function seven() { return 7; }
for (turn = 0; turn < rounds; turn++) {
	// An own property.
	round(gets, function (f) { var o = layout(5, true); same('warm get', f(o), 5); },
	    function (i) { return layout(100 + i, i % 4 !== 0); },
	    function (f, o, i) { same('get', f(o), i % 4 !== 0 ? 100 + i : undefined); });

	// One of the prototype, and of the one after it: the shape of the object, or of a prototype, goes.
	round(firsts, function (f) { var o = Object.create(layout(5, true)); o.own = 1; same('warm get 1', f(o), 5); },
	    function (i) { var o = Object.create(layout(100 + i, i % 4 !== 0)); if (i & 1) o.own = 1; return o; },
	    function (f, o, i) { same('get 1', f(o), i % 4 !== 0 ? 100 + i : undefined); });
	round(seconds, function (f) { same('warm get 2', f(Object.create(Object.create(layout(5, true)))), 5); },
	    function (i) { return Object.create(Object.create(layout(100 + i, i % 4 !== 0))); },
	    function (f, o, i) { same('get 2', f(o), i % 4 !== 0 ? 100 + i : undefined); });

	// A method.
	round(calls, function (f) { same('warm call', f(layout(seven, true)), 7); },
	    function (i) { return layout(function () { return i; }, true); },
	    function (f, o, i) { same('call', f(o), i); });

	// Stores, into a property that is there and one that is not.
	[puts, strict_puts].forEach(function (list) {
		round(list, function (f) { var o = layout(5, true); f(o, 6); same('warm put', o.x, 6); },
		    function (i) { return layout(5, i % 4 !== 0); },
		    function (f, o, i) { f(o, i); same('put', o.x, i); check('put into another', others(o)); });
	});

	// Definitions, which remember the shape before and the one after.
	round(adds, function (f) { var o = layout(5, false); new f(o); same('warm add', o.x, 7); },
	    function () { return layout(5, false); },
	    function (f, o) {
		var count = Object.keys(o).length;
		new f(o);
		same('add', o.x, 7);
		same('add, keys', Object.keys(o).length, count + 1);
		check('add into another', others(o));
	    });

	// The same where only the shape after goes: the next object has the one before.
	stays = [];
	round(adds, function (f, i) {
		if (stays.length === i) stays.push(layout(5, false));
		var o = Object.assign({}, stays[i]);
		new f(o);
		same('warm add again', o.x, 7);
	    },
	    function (i) { return Object.assign({}, stays[i]); },
	    function (f, o, i) {
		new f(o);
		same('add again', o.x, 7);
		same('add again, keys', Object.keys(o).join(), Object.keys(stays[i]).concat('x').join());
		check('add again into another', others(o));
	    });
}

// Global names: the shape of the global object with one goes when that is deleted.
var readers = [], threw;
for (i = 0; i < COUNT; i++) readers.push(new Function('return gone' + i));
for (turn = 0; turn < rounds * COUNT; turn++) {
	i = turn % COUNT;
	globalThis['gone' + i] = turn;
	same('global', readers[i](), turn);
	same('global again', readers[i](), turn);
	delete globalThis['gone' + i];
	gc();
	globalThis['gone' + (i + 1) % COUNT] = -1;
	threw = false;
	try { readers[i](); } catch (e) { threw = e instanceof ReferenceError; }
	check('deleted global is not defined', threw);
	delete globalThis['gone' + (i + 1) % COUNT];
}
print('done');
JS
sed 's/ROUNDS/30/' "$work/cache.js" > "$work/cache-30.js"
sed 's/ROUNDS/3/' "$work/cache.js" > "$work/cache-3.js"
run cache-interpreter "$work/cache-30.js" BROWSER_JIT=0
run cache-baseline "$work/cache-30.js" BROWSER_JIT=1 BROWSER_JIT_BASELINE=1 BROWSER_JIT_SEAL_BYTES=0
run cache-optimizing "$work/cache-30.js" BROWSER_JIT=2 BROWSER_JIT_BASELINE=1 BROWSER_JIT_OPT=2 BROWSER_JIT_SEAL_BYTES=0
run cache-bodies "$work/cache-3.js" BROWSER_JIT=0 VM_GC_BODIES=1
run cache-bodies-baseline "$work/cache-3.js" BROWSER_JIT=1 BROWSER_JIT_BASELINE=1 BROWSER_JIT_SEAL_BYTES=0 VM_GC_BODIES=1
run cache-moving "$work/cache-3.js" VM_GC_BODIES=1 VM_GC_MOVE=64 VM_GC_VERIFY=1

# The transitions and the key tables of a shape that stays, when some of what was made from it goes.
cat "$work/common.js" - > "$work/tree.js" <<'JS'
function based(size) { var o = {}, i; for (i = 0; i < size; i++) o['b' + i] = i; return o; }
function intact(what, o, size, key, value) {
	var want = [], i;
	for (i = 0; i < size; i++) { want.push('b' + i); same(what + ' b' + i, o['b' + i], i); }
	if (key !== undefined) { want.push(key); same(what + ' ' + key, o[key], value); }
	same(what + ' keys', Object.keys(o).join(), want.join());
}
// Few and many transitions, a path walked and one with a table, of which all, most, some or none stay.
[2, 20].forEach(function (size) {
	[3, 16, 17, 200].forEach(function (count) {
		[1, 2, 7, 50, 1000].forEach(function (every) {
			var what = size + '/' + count + '/' + every, base = based(size), kept = [], o, i, turn;
			for (i = 0; i < count; i++) {
				o = based(size);
				o['t' + i] = i;
				same(what, o['t' + i], i);
				if (i % every === every - 1) kept.push([i, o]);
			}
			o = null;
			for (turn = 0; turn < 2; turn++) {
				gc();
				kept.forEach(function (k) { intact(what + ' kept', k[1], size, 't' + k[0], k[0]); });
				intact(what + ' base', base, size);
				check(what + ' base lacks', !('t0' in base) && !('t' + (count - 1) in base));
				for (i = count - 1; i >= 0; i--) {
					o = based(size);
					o['t' + i] = -i;
					intact(what + ' again', o, size, 't' + i, -i);
					check(what + ' again lacks', !('t' + (i + 1) in o));
				}
				o = null;
			}
		});
	});
});
// Symbols are freed with the shapes that have them as keys, and their places taken by others.
var base = based(20), list, i, turn, o;
for (turn = 0; turn < 50; turn++) {
	list = [];
	for (i = 0; i < 40; i++) list.push(Symbol('s' + i));
	list.forEach(function (s) { check('no such symbol', !(s in base) && base[s] === undefined); });
	list.forEach(function (s, i) {
		o = i & 1 ? based(20) : base;
		o[s] = i;
		same('symbol', o[s], i);
		if (o === base) delete o[s];
		check('others', !(list[(i + 1) % 40] in o) && o.b19 === 19);
	});
	intact('with symbols', base, 20);
	o = list = null;
	gc();
}
// Functions, and what their first properties and prototypes are made from.
for (turn = 0; turn < 20; turn++) {
	list = [];
	for (i = 0; i < 20; i++) list.push(new Function('a', 'b', 'return a + b + ' + i));
	gc();
	list.forEach(function (f, i) {
		same('length', f.length, 2);
		same('name', f.name, 'anonymous');
		same('constructor', f.prototype.constructor, f);
		same('call', f(1, 2), 3 + i);
		f['extra' + next(1000)] = 1;
	});
}
// A native that counts as holding cells while it calls a script.
o = JSON.parse('{"a":{"x":1,"y":2},"b":{"y":3,"x":4},"c":[1,2,{"z":5}]}', function (key, value) {
	var t = based(12), i;
	for (i = 0; i < 50; i++) { t['r' + next(100)] = i; delete t['b' + next(12)]; }
	t = null;
	gc();
	return value;
});
same('reviver', JSON.stringify(o), '{"a":{"x":1,"y":2},"b":{"y":3,"x":4},"c":[1,2,{"z":5}]}');
print('done');
JS
run tree "$work/tree.js" BROWSER_JIT=1
run tree-bodies "$work/tree.js" VM_GC_BODIES=1
run tree-moving "$work/tree.js" VM_GC_BODIES=64 VM_GC_MOVE=256 VM_GC_VERIFY=1

# A page and two workers, each with a heap of its own, at the same time: the objects mean the same, and the process stays small.
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><script>
function work(count) {
	var names = [], o = { fixed: 1 }, model = {}, seed = 2463534242, wrong = 0, i, k;
	function read(o, k) { return o[k]; }
	function readFixed(o) { return o.fixed; }
	for (i = 0; i < 30; i++) names.push('p' + i);
	for (i = 0; i < count; i++) {
		seed ^= seed << 13; seed ^= seed >>> 17; seed ^= seed << 5;
		k = (seed >>> 8) % 30;
		if (model[k] !== undefined) { if (read(o, names[k]) !== model[k]) wrong++; model[k] = undefined; delete o[names[k]]; }
		else { model[k] = i; o[names[k]] = i; }
		if (readFixed(o) !== 1) wrong++;
	}
	return wrong;
}
var source = URL.createObjectURL(new Blob([work.toString() + '; onmessage = function (e) { postMessage(work(e.data)); };']));
var waiting = 2, wrong = 0, i, worker;
for (i = 0; i < 2; i++) {
	worker = new Worker(source);
	worker.onerror = function (e) { console.log('FAIL worker ' + e.message); };
	worker.onmessage = function (e) { wrong += e.data; if (--waiting === 0) console.log(wrong === 0 ? 'OK page' : 'FAIL page ' + wrong); };
	worker.postMessage(TURNS);
}
wrong += work(TURNS);
</script>
HTML
turns=400000
[ "$sanitized" = 0 ] || turns=20000
sed "s/TURNS/$turns/g" "$work/page.html" > "$work/page-run.html"
BROWSER_WORKER=1 MALLOC_ARENA_MAX=1 timeout 300 /usr/bin/time -f 'RESIDENT %M' "$browser" --run --threads --settle-ms=10000 "file://$work/page-run.html" > "$work/page.out" 2> "$work/page.err"
code=$?
rss=$(sed -n 's/^RESIDENT //p' "$work/page.err" | tail -n 1)
if [ "$code" -ne 0 ] || ! grep -q '^OK page$' "$work/page.out"; then
	echo "FAIL page (exit $code)"
	head -n 20 "$work/page.out" "$work/page.err"
	status=1
elif [ "$sanitized" = 0 ] && [ "${rss:-0}" -gt 400000 ]; then
	echo "FAIL page (rss=${rss}KiB)"
	status=1
else
	echo "PASS page (rss=${rss:-?}KiB)"
fi

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
