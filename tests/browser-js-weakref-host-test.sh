#!/bin/sh
# Checks WeakRef and FinalizationRegistry (js/builtin_weakref.c) on the Linux
# host with browser --js: what a target may be, that a target nothing else
# reaches is collected, that the job which made or read a reference keeps its
# target, and that the cleanup function is called once for each target that
# died.  A registry's records are looked up by their tokens, whatever became
# of the others meanwhile, in a time that does not grow with their number.
# The scripts run again with the collector moving every cell, with a
# small nursery, with each collection checked, with every cell old after its
# first copy, and without the just-in-time compilers.
# Last line: browser-js-weakref-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-weakref-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-weakref}
name=browser-js-weakref-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# Runs one script, with the environment given after it: it must print no FAIL line, reach its last line "done" and exit 0.
run() {
	what=$1
	script=$2
	shift 2
	began=$(date +%s%3N)
	output=$(env "$@" timeout 600 "$browser" --js "$script" 2>&1)
	code=$?
	ended=$(date +%s%3N)
	if [ "$code" -eq 0 ] &&
	    ! printf '%s\n' "$output" | grep -q '^FAIL' &&
	    printf '%s\n' "$output" | grep -qx 'done'; then
		echo "PASS $what ($((ended - began)) ms)"
	else
		printf '%s\n' "$output" | head -n 60
		echo "FAIL $what (exit $code, $((ended - began)) ms)"
		status=1
	fi
}

# What every script starts with, after the line that says how much of its work it does.
cat > "$work/common.js" <<'JS'
function check(what, ok, detail) { if (!ok) print('FAIL ' + what + (detail === undefined ? '' : ': ' + detail)); }
function same(what, got, want) { check(what, got === want, 'got ' + String(got) + ', want ' + String(want)); }
function throwsType(what, f) {
	try { f(); } catch (e) { check(what, e instanceof TypeError, String(e)); return; }
	print('FAIL ' + what + ': no exception');
}

// What a job read stays until it ends: a job of its own is what forgetting that stands for.
function settle() {
	if (typeof gcclearkept === 'function') gcclearkept();
	gc();
}
JS

cat > "$work/weakref-body.js" <<'JS'
var i, refs, held, left, r, s, t, dropped, bytes;

// What may be a target.
throwsType('no new', function () { WeakRef({}); });
throwsType('no target', function () { new WeakRef(); });
throwsType('a number', function () { new WeakRef(1); });
throwsType('null', function () { new WeakRef(null); });
throwsType('a string', function () { new WeakRef('a'); });
throwsType('a registered symbol', function () { new WeakRef(Symbol.for('a')); });
try {
	s = Symbol('a');
	same('a symbol', new WeakRef(s).deref(), s);
	same('a well-known symbol', new WeakRef(Symbol.iterator).deref(), Symbol.iterator);
} catch (e) { print('FAIL a symbol as the target: ' + e); }
throwsType('deref of an object', function () { WeakRef.prototype.deref.call({}); });
throwsType('deref of the prototype', function () { WeakRef.prototype.deref(); });
throwsType('deref of a WeakMap', function () { WeakRef.prototype.deref.call(new WeakMap()); });
same('no own property', Reflect.ownKeys(new WeakRef({})).length, 0);
same('its tag', Object.prototype.toString.call(new WeakRef({})), '[object WeakRef]');
class Named extends WeakRef { name() { return 'named'; } }
same('of a class of the script', new Named(settle).deref(), settle);
same('its method', new Named(settle).name(), 'named');

// A prototype that a getter gives, which collects between the check of the target and the object.
function Odd() {}
Object.defineProperty(Odd = Odd.bind(), 'prototype', { get: function () { settle(); return Named.prototype; } });
r = Reflect.construct(WeakRef, [{ kept: 1 }], Odd);
same('made after a collection', r.deref().kept, 1);
check('the prototype of new.target', r instanceof Named);

// Targets nothing else reaches are collected, and stay gone.
function many(n) {
	var list = [], k;
	for (k = 0; k < n; k++) list.push(new WeakRef({ number: k }));
	return list;
}
function alive(list) {
	var n = 0, k;
	for (k = 0; k < list.length; k++) if (list[k].deref() !== undefined) n++;
	return n;
}
i = SMALL ? 20 : 1000;
refs = many(i);
settle();
left = alive(refs);
check('the targets are collected', left < Math.max(3, i / 100), left + ' of ' + i + ' are left');
settle();
check('and do not come back', alive(refs) <= left);

// The same for targets that have become old.
refs = many(i);
held = refs.map(function (ref) { return ref.deref(); });
settle(); settle(); settle();
same('the held ones stay', alive(refs), i);
for (left = 0, t = 0; t < i; t++) if (refs[t].deref() === held[t] && held[t].number === t) left++;
same('and are the same objects', left, i);
held = null;
settle();
left = alive(refs);
check('the old targets are collected', left < Math.max(3, i / 100), left + ' of ' + i + ' are left');

// A symbol is one as well.
try {
	r = (function () { return new WeakRef(Symbol('gone')); })();
	settle();
	same('a symbol is collected', r.deref(), undefined);
} catch (e) { print('FAIL a symbol to collect: ' + e); }

// The job that made the reference keeps the target, and so does the one that read it.
r = (function () { return new WeakRef({ x: 1 }); })();
gc(); gc();
same('kept by the job that made it', r.deref().x, 1);
if (typeof gcclearkept === 'function') {
	t = { x: 2 };
	r = new WeakRef(t);
	gcclearkept();
	r.deref();
	t = null;
	gc(); gc();
	same('kept by the job that read it', r.deref().x, 2);
}

// Two references to one target, of which one dies first.
(function () {
	var target = { x: 3 };
	dropped = new WeakRef(target);
	r = new WeakRef(target);
})();
dropped = null;
gc();
same('kept without the first reference', r.deref().x, 3);
settle();
same('collected with both', r.deref(), undefined);

// A target that refers to its own reference.
r = (function () { var o = {}; o.self = new WeakRef(o); return o.self; })();
settle();
same('a cycle is collected', r.deref(), undefined);

// Many reads by one job do not add up.
r = new WeakRef(settle);
settle(); bytes = heapstats().live_bytes;
for (i = 0; i < (SMALL ? 1000 : 100000); i++) r.deref();
settle();
check('reading takes no memory', heapstats().live_bytes - bytes < 65536, heapstats().live_bytes - bytes);

// The microtasks of a job are part of it.
r = (function () { return new WeakRef({ x: 4 }); })();
Promise.resolve().then(function () {
	gc();
	same('kept by the microtasks', r.deref().x, 4);
}).then(function () {
	gc();
	same('and by the last of them', r.deref().x, 4);
	print('done');
});
JS

cat > "$work/registry-body.js" <<'JS'
var registries = [], script = true;

// Calls f once in a job of its own, after the calls that wait now.
function later(f) {
	var registry = new FinalizationRegistry(function () { f(); });
	registries.push(registry);
	(function () { registry.register({}, 0); })();
	settle();
}

// Registers n new targets, held as from, from + 1 and so on, with a token when there is one.
function targets(registry, from, n, token) {
	var k;
	for (k = 0; k < n; k++) registry.register({ number: k }, from + k, token);
}

// The checks of the arguments.
var any = new FinalizationRegistry(function () {});
throwsType('no new', function () { FinalizationRegistry(function () {}); });
throwsType('no function', function () { new FinalizationRegistry(); });
throwsType('an object for the function', function () { new FinalizationRegistry({}); });
throwsType('a target that is a number', function () { any.register(1, 2); });
throwsType('a target that is a registered symbol', function () { any.register(Symbol.for('a'), 2); });
throwsType('the target as what is held', function () { var o = {}; any.register(o, o); });
throwsType('a token that is a number', function () { any.register({}, 1, 1); });
throwsType('a token that is null', function () { any.register({}, 1, null); });
throwsType('unregister of undefined', function () { any.unregister(); });
throwsType('unregister of a number', function () { any.unregister(1); });
throwsType('register of an object', function () { FinalizationRegistry.prototype.register.call({}, {}, 1); });
throwsType('unregister of an object', function () { FinalizationRegistry.prototype.unregister.call({}, {}); });
try {
	same('register gives nothing', any.register({}, 1, undefined), undefined);
	any.register(Symbol('a'), 1, Symbol('b'));
	any.register(Symbol.iterator, 1);
} catch (e) { print('FAIL a symbol as the target: ' + e); }
same('its tag', Object.prototype.toString.call(any), '[object FinalizationRegistry]');

// unregister says whether there was a record, and takes all of the token's.
(function () {
	var token = {}, other = {}, one = {}, two = {};
	any.register(one, 1, token); any.register(two, 2, token); any.register(one, 3, other);
	same('unregister', any.unregister(token), true);
	same('unregister again', any.unregister(token), false);
	same('the other token', any.unregister(other), true);
	any.register(one, 1, one);
	same('the target as the token', any.unregister(one), true);
})();

// Each target once, with what is held, in a job of its own.
var calls = [], counted = new FinalizationRegistry(function (value) {
	'use strict';
	if (script) print('FAIL called while the script runs');
	if (this !== undefined || arguments.length !== 1) print('FAIL the this or the arguments of a call');
	calls.push(value);
	if (calls.length % 50 === 0) gc();
});
var alive = {}, heldAlive = {}, count = SMALL ? 30 : 1000;
targets(counted, 0, count);
counted.register(alive, 'alive');
(function () { var o = {}; heldAlive.target = o; counted.register(o, heldAlive); })();
(function () { var o = {}; counted.register(o, 'twice'); counted.register(o, 'twice'); })();
settle();
later(function () {
	var numbers = calls.filter(function (x) { return typeof x === 'number'; }).sort(function (a, b) { return a - b; });
	same('one call for each target', numbers.length, count);
	check('with what is held', numbers.every(function (x, k) { return x === k; }));
	same('a target registered twice', calls.filter(function (x) { return x === 'twice'; }).length, 2);
	same('no other call', calls.length, count + 2);
	any.register(alive, 0);
	unregistered();
});

// A record that is taken away between the death and the call has none; a token that dies changes nothing.
function unregistered() {
	var token = {}, gone = [], registry = new FinalizationRegistry(function (value) { gone.push(value); });
	registries.push(registry);
	targets(registry, 0, 10, token);
	(function () { var k; for (k = 0; k < 5; k++) registry.register({}, 'token died ' + k, {}); })();
	(function () { var k, o; for (k = 0; k < 5; k++) { o = {}; registry.register(o, 'own token ' + k, o); } })();
	settle();
	same('unregister after the death', registry.unregister(token), true);
	same('unregister after the death again', registry.unregister(token), false);
	later(function () {
		same('the calls of the others', gone.length, 10);
		check('none of those taken away', gone.every(function (x) { return typeof x === 'string'; }), gone.join());
		busy();
	});
}

// A cleanup function that does all it may: it registers, collects, takes records away and throws.
function busy() {
	var token = {}, seen = {}, total = 0, again = 0, n = SMALL ? 10 : 200;
	var registry = new FinalizationRegistry(function (value) {
		var k;
		if (seen[value]) print('FAIL called twice for ' + value);
		seen[value] = true;
		total++;
		if (value === 'taken') print('FAIL called for one that was taken away');
		if (total === 3) targets(registry, 10000, 100);
		if (total === 5) { settle(); again++; }
		if (total === 7) { registry.unregister(token); again++; }
		if (total === 9 || total === n) throw new Error('thrown by the cleanup function, as the test has it');
	});
	registries.push(registry);
	targets(registry, 0, n);
	settle();
	// These die behind the ones above, whose seventh call takes them away.
	(function () { var k; for (k = 0; k < 20; k++) registry.register({}, 'taken', token); })();
	later(function () {
		// The two that threw put the rest behind this one.
		later(function () { later(function () { later(function () {
			same('every call came', total, n + 100);
			same('and did its work', again, 2);
			dropped();
		}); }); });
	});
}

// A registry that nothing reaches: a call may or may not come, but no record has two.
function dropped() {
	var seen = {};
	(function () {
		var k, registry;
		for (k = 0; k < 20; k++) {
			registry = new FinalizationRegistry(function (value) {
				if (seen[value]) print('FAIL called twice for a dropped registry, ' + value);
				seen[value] = true;
			});
			targets(registry, k * 100, 10);
		}
	})();
	settle(); settle();
	later(memory);
}

// The memory of records that came and went is given back.
function memory() {
	var registry = new FinalizationRegistry(function () { print('FAIL a call for a record that was taken away'); });
	var token = {}, turn, k, bytes, kept = [], one = {}, turns = SMALL ? 5 : 100, each = SMALL ? 50 : 1000;
	registries.push(registry);
	registries.length = 1;
	registries[0] = registry;
	settle(); bytes = heapstats().live_bytes;
	for (turn = 0; turn < turns; turn++) {
		for (k = 0; k < each; k++) registry.register(one, k, k % 2 ? token : one);
		same('the records of a token', registry.unregister(token), true);
		same('the records of the other', registry.unregister(one), true);
	}
	settle();
	check('the memory of the records', heapstats().live_bytes - bytes < 262144, heapstats().live_bytes - bytes);
	tokens();
}

// The records of a token are found among many that come, go, die and move, as a list of the script has them.
function tokens() {
	var called = 0, registry = new FinalizationRegistry(function () { called++; });
	var seed = 1, own = [], count = [], held = [], steps = SMALL ? 300 : 6000, k, step, wrong = 0, left = 0;
	function random(n) { seed = (seed * 1103515245 + 12345) % 2147483648; return Math.floor(seed / 65536) % n; }
	function drop(k) {
		if (registry.unregister(own[k]) !== (count[k] > 0)) wrong++;
		count[k] = 0;
	}
	registries = [registry];
	for (k = 0; k < 40; k++) { own.push(k % 8 ? { number: k } : Symbol(k)); count.push(0); }
	for (step = 0; step < steps; step++) {
		k = random(40);
		switch (random(8)) {
		case 0: drop(k); break;
		case 1: own[k] = { number: k }; count[k] = 0; break;
		case 2: registry.register({}, step); break;
		case 3: registry.register({}, step, {}); break;
		default: registry.register(own, step, own[k]); count[k]++;
		}
		if (step % (steps / 10) === 0) settle();
		// Now and then most of them go, and the places of the rest become fewer.
		if (step % (steps / 5) === steps / 10) for (k = 2; k < 40; k++) drop(k);
	}
	for (k = 0; k < 40; k++) { left += count[k]; drop(k); drop(k); }
	same('the records of each token', wrong, 0);
	check('there were some at the end', left > 0);
	quick();
}

// Taking records away one by one takes no longer for each when there are many; many calls at once all come, and the registry goes on after them.
function quick() {
	var n = MANY, called = 0, list = [], k, began;
	var registry = new FinalizationRegistry(function () { called++; });
	registries = [registry];
	for (k = 0; k < n; k++) { list.push({ k: k }); registry.register(list[k], k, list[k]); }
	began = Date.now();
	for (k = 0; k < n; k++) if (!registry.unregister(list[k])) print('FAIL no record of token ' + k);
	check('taking many away', Date.now() - began < 3000, (Date.now() - began) + ' ms');
	list = null;
	targets(registry, 0, n);
	settle();
	later(function () {
		same('every one of many was called', called, n);
		for (k = 0; k < 20; k++) registry.register(quick, k, k % 2 ? registry : quick);
		same('a token after them', registry.unregister(registry), true);
		same('the other one', registry.unregister(quick), true);
		same('and no more of it', registry.unregister(quick), false);
		print('done');
	});
}

script = false;
JS

# Each script in a form: its name, whether it does less, and the environment.  many is the number of records that are
# many for it: a form that collects at every place takes a time for them that says nothing.
form() {
	label=$1
	small=$2
	shift 2
	for script in weakref registry; do
		{
			echo "var SMALL = $small, MANY = $many;"
			cat "$work/common.js"
			cat "$work/$script-body.js"
		} > "$work/$script-$label.js"
		run "$script-$label" "$work/$script-$label.js" "$@"
	done
}

many=60000
form plain false
form young false VM_GC_YOUNG=64,64
form interpreter false BROWSER_JIT=0
many=1000
form moving false VM_GC_MOVE=1 VM_GC_BODIES=1
form young-moving false VM_GC_YOUNG=64,64 VM_GC_MOVE=1 VM_GC_BODIES=1
form verified true VM_GC_YOUNG=64,64 VM_GC_VERIFY=1
form tenured false VM_GC_AGE=1 VM_GC_MOVE=1 VM_GC_BODIES=1

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
