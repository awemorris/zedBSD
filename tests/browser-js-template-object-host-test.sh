#!/bin/sh
# Checks the object a tagged template passes its tag (GetTemplateObject; js/compile_expr.c,
# vm/interpreter.c) on the Linux host with browser --js: one frozen object for each place in
# the source, the same one however often and from wherever the place runs.
# Last line: browser-js-template-object-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-template-object-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-template-object}
name=browser-js-template-object-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# The script: it prints a FAIL line for what is wrong, and "done" at its end.
cat > "$work/template-object.js" <<'JS'
function check(what, ok, detail) { if (!ok) print('FAIL ' + what + (detail === undefined ? '' : ': ' + detail)); }
function same(what, got, want) { check(what, got === want, 'got ' + String(got) + ', want ' + String(want)); }
function tag(s) { return s; }

// Arrays that are dropped at once, so that collections run while the places are used.
var junk;
function churn(turn) { if (turn % 100 === 0) { junk = []; for (var i = 0; i < 2000; i++) junk.push([turn, 'junk' + i]); } }

// One place, many times, from each kind of function: one object for the place.
function count_kinds(what, make) {
	var seen = new Set(), turn;
	for (turn = 0; turn < 20000; turn++) {
		seen.add(make(turn));
		churn(turn);
	}
	same(what, seen.size, 1);
}
var holder = { m() { return tag`method ${1} rest`; } };
count_kinds('method', function () { return holder.m(); });
function ternary(a) { return a ? tag`ternary ${a}` : null; }
count_kinds('ternary', function () { return ternary(1); });
count_kinds('arrow', () => tag`arrow ${2}`);
var make_closure = function () { var k = 0; return function () { k++; return tag`closure ${k}`; }; }();
count_kinds('closure', function () { return make_closure(); });
function outer() { function inner() { return tag`nested ${tag`deeper ${3}`} end`; } return inner(); }
count_kinds('nested outer', function () { return outer(); });
function recurse(n) { var s = tag`recursive ${n}`; if (n > 0) check('recursion', recurse(n - 1) === s); return s; }
count_kinds('recursion', function () { return recurse(3); });
function* generate() { for (;;) { yield tag`generator ${0}`; } }
var generator = generate();
count_kinds('generator', function () { return generator.next().value; });
function construct() { this.s = tag`construct ${0}`; }
count_kinds('construct', function () { return new construct().s; });

// The same across the closures of one place (the code is one), and across the calls of a tag that is a member.
var made = [];
for (var i = 0; i < 3; i++) made.push(function () { return tag`shared`; });
check('closures of one place', made[0]() === made[1]() && made[1]() === made[2]());
var object = { t(s) { return s; } };
function member() { return object.t`member ${1}`; }
same('member tag', member(), member());

// Two places are two objects, even with the same text, in one statement and in a function.
function two() { var a = tag`twin ${1}`, b = tag`twin ${1}`; return [a, b]; }
check('two places differ', two()[0] !== two()[1]);
check('two places are each kept', two()[0] === two()[0] && two()[1] === two()[1]);

// A regular expression of the same text in the same function has a pattern of its own.
function mixed() { var r = /abc/g, s = tag`abc`, t = /abc/g, u = tag`abc`; return [r, s, t, u]; }
var m1 = mixed(), m2 = mixed();
check('strings beside a regexp', m1[1] === m2[1] && m1[3] === m2[3] && m1[1] !== m1[3]);
same('regexp beside strings', m2[0].source + m2[0].flags + m2[2].source, 'abcgabc');
check('regexp runs', m2[0].test('xabc') && m2[2].test('abc'));
same('strings beside a regexp text', m2[1][0] + m2[1].raw[0], 'abcabc');

// A function with many constants, so that the compiler's table of them is made again several times
// while the places' constants stand in it, and later constants of the same texts are their own.
var body = 'var out = [], first = tag`abc`, second = tag`k0 ${1} k1`;';
for (var c = 0; c < 400; c++) body += 'out.push("k' + c + '", ' + (c + 0.5) + ');';
body += 'var r = /abc/, q = /k1/; var third = tag`abc`; out.push("abc", "k0", "k1");';
body += 'return [first, second, third, r, q, out];';
var many = new Function('tag', body);
var a1 = many(tag), a2 = many(tag);
check('many constants: first', a1[0] === a2[0]);
check('many constants: second', a1[1] === a2[1]);
check('many constants: third', a1[2] === a2[2] && a1[2] !== a1[0]);
check('many constants: regexps', a2[3].test('abc') && a2[4].test('k1'));
same('many constants: texts', a2[0][0] + a2[1][0] + a2[1][1] + a2[2][0], 'abck0  k1abc');
same('many constants: the rest', a2[5].length, 803);
same('many constants: the last', a2[5].slice(-3).join(), 'abc,k0,k1');

// What the object is: frozen with its raw array, raw not enumerable, the lengths as given.
var s = tag`one ${1} two ${2} \u{41}`;
check('frozen', Object.isFrozen(s));
check('raw frozen', Object.isFrozen(s.raw));
check('not extensible', !Object.isExtensible(s) && !Object.isExtensible(s.raw));
check('arrays', Array.isArray(s) && Array.isArray(s.raw));
same('keys', Object.keys(s).join(), '0,1,2');
same('raw keys', Object.keys(s.raw).join(), '0,1,2');
same('own names', Object.getOwnPropertyNames(s).join(), '0,1,2,length,raw');
function flags(o, key) { var d = Object.getOwnPropertyDescriptor(o, key); return [d.writable, d.enumerable, d.configurable].join(); }
same('raw descriptor', flags(s, 'raw'), 'false,false,false');
same('length descriptor', flags(s, 'length'), 'false,false,false');
same('element descriptor', flags(s, '1'), 'false,true,false');
same('raw element descriptor', flags(s.raw, '1'), 'false,true,false');
same('length', s.length * 10 + s.raw.length, 33);
same('cooked', s.join('|'), 'one | two | A');
same('raw', s.raw.join('|'), 'one | two | \\u{41}');
(function () {
	'use strict';
	function write(f) { try { f(); } catch (e) { return e.constructor.name; } return 'no error'; }
	same('write element', write(function () { s[0] = 'x'; }), 'TypeError');
	same('write raw', write(function () { s.raw = []; }), 'TypeError');
	same('add', write(function () { s.more = 1; }), 'TypeError');
	same('add to raw', write(function () { s.raw[3] = 1; }), 'TypeError');
	same('delete', write(function () { delete s[0]; }), 'TypeError');
})();
same('String.raw', String.raw`a\n${1}b`, 'a\\n1b');
var one = tag``;
same('empty', one.length + ':' + one[0].length + ':' + one.raw[0].length, '1:0:0');
var bad = tag`\unicode ${0} fine ${1} \x`;
check('invalid escape', bad[0] === undefined && bad[2] === undefined && bad[1] === ' fine ' && 0 in bad && 2 in bad);
same('invalid escape raw', bad.raw.join('|'), '\\unicode | fine | \\x');
check('long text', tag`${0}${'x'.repeat(10)}a rather long piece of text that is certainly longer than any atom would be kept as, so that it is a plain string constant of its own`[2].length > 100);
var many_parts = tag`${0}${1}${2}${3}${4}${5}${6}${7}${8}${9}`;
same('many parts', many_parts.length, 11);

// Each eval and each new Function compiles its own places.
function eval_once() { return (0, eval)('tag`eval`'); }
check('eval twice', eval_once() !== eval_once());
var f1 = new Function('tag', 'return tag`made`;'), f2 = new Function('tag', 'return tag`made`;');
check('new Function twice', f1(tag) !== f2(tag) && f1(tag) === f1(tag));

// As a key, which is how libraries find what they made for a template.
var cache = new WeakMap(), misses = 0;
function html(strings) { var v = cache.get(strings); if (v === undefined) { misses++; cache.set(strings, v = {}); } return v; }
for (var turn = 0; turn < 1000; turn++) { html`<div>${turn}</div>`; churn(turn); }
same('cache misses', misses, 1);

// Async functions.
var places = new Set();
async function waits() { var a = tag`async before`; await 0; var b = tag`async after`; return [a, b]; }
var runs = [];
for (var k = 0; k < 200; k++) runs.push(waits().then(function (v) { places.add(v[0]); places.add(v[1]); }));
Promise.all(runs).then(function () { same('async', places.size, 2); print('done'); });
JS

# The interpreter alone, then the baseline compiler, then the optimizing one.
for jit in 0 1 2; do
	output=$(BROWSER_JIT=$jit timeout 120 "$browser" --js "$work/template-object.js" 2>&1)
	code=$?
	if [ "$code" -eq 0 ] && [ "$output" = done ]; then
		echo "PASS template-object jit $jit"
	else
		printf '%s\n' "$output"
		echo "FAIL template-object jit $jit (exit $code)"
		status=1
	fi
done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
