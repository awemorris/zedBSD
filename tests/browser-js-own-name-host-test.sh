#!/bin/sh
# Checks what writing a named function expression's own name does (js/compile_expr.c) on the Linux host with
# browser --js: nothing in sloppy code, a TypeError object in strict code, whatever writes it and from wherever;
# and that a call as the target of a write is a ReferenceError object.
# Last line: browser-js-own-name-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-own-name-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-own-name}
name=browser-js-own-name-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# The script: it prints a FAIL line for what is wrong, and "done" at its end.
cat > "$work/own-name.js" <<'JS'
function check(what, ok, detail) { if (!ok) print('FAIL ' + what + (detail === undefined ? '' : ': ' + detail)); }
function same(what, got, want) { check(what, got === want, 'got ' + String(got) + ', want ' + String(want)); }
// What running a body does: the name of the error it throws ("string ..." for a thrown string), else its value.
function outcome(f) {
	try {
		return String(f());
	} catch (e) {
		return e instanceof Error ? e.constructor.name : 'thrown ' + typeof e;
	}
}

// The ways to write a name, each as the body of a function: the value it gives in sloppy code (the name is not changed).
var writes = [
	['assign', 'return (me = 3) + typeof me;', '3function'],
	['add assign', 'return typeof (me += 1) + typeof me;', 'stringfunction'],
	['and assign', 'return (me &&= 4) + typeof me;', '4function'],
	['or assign, no write', 'return typeof (me ||= 4) + typeof me;', 'functionfunction', true],
	['nullish assign, no write', 'return typeof (me ??= 4) + typeof me;', 'functionfunction', true],
	['increment', 'return String(++me) + typeof me;', 'NaNfunction'],
	['decrement after', 'return String(me--) + typeof me;', 'NaNfunction'],
	['array pattern', '[me] = [5]; return typeof me;', 'function'],
	['array rest', '[...me] = [5]; return typeof me;', 'function'],
	['object pattern', '({ me } = { me: 5 }); return typeof me;', 'function'],
	['pattern default', '({ a: me = 7 } = {}); return typeof me;', 'function'],
	['for in', 'for (me in { a: 1 }); return typeof me;', 'function'],
	['for of', 'for (me of [1]); return typeof me;', 'function'],
	['parenthesized', '(me) = 3; return typeof me;', 'function'],
	['no iteration', 'for (me of []); return typeof me;', 'function', true]
];
var kinds = [
	['function', function (head, body) { return '(function me() { ' + head + body + ' })()'; }],
	['closure', function (head, body) { return '(function me() { ' + head + 'return (function () { ' + body + ' })(); })()'; }],
	['arrow', function (head, body) { return '(function me() { ' + head + 'return (() => { ' + body + ' })(); })()'; }],
	['eval', function (head, body) { return '(function me() { ' + head + 'return eval(' + JSON.stringify('(() => { ' + body + ' })()') + '); })()'; }],
	['generator', function (head, body) { return '(function* me() { ' + head + body + ' })().next().value'; }],
	['strict closure', function (head, body) { return '(function me() { return (function () { ' + head + body + ' })(); })()'; }],
	['strict eval', function (head, body) { return '(function me() { return eval(' + JSON.stringify(head + '(() => { ' + body + ' })()') + '); })()'; }]
];
kinds.forEach(function (kind) {
	writes.forEach(function (write) {
		same(kind[0] + ' sloppy ' + write[0], outcome(function () { return (0, eval)(kind[1]('', write[1])); }), write[2]);
		same(kind[0] + ' strict ' + write[0], outcome(function () { return (0, eval)(kind[1]('"use strict"; ', write[1])); }), write[3] ? write[2] : 'TypeError');
	});
});

// Strictness is the writer's, not the named function's: the code of a class in a sloppy function is strict.
same('class method in sloppy code', outcome(function me() { return new (class { m() { me = 1; } })().m(); }), 'TypeError');
same('class field in sloppy code', outcome(function me() { new (class { x = (me = 1); })(); }), 'TypeError');

same('static block in sloppy code', outcome(function me() { class A { static { me = 1; } } }), 'TypeError');

// The write comes after its value: what the value does is seen, and its own error comes first.
var seen = 0;
same('value first', outcome(function me() { 'use strict'; me = ++seen; }), 'TypeError');
same('value ran', seen, 1);
same('value throws first', outcome(function me() { 'use strict'; me = missing; }), 'ReferenceError');
same('default parameter', outcome(function me(a = (me = 1)) { return typeof me; }), 'function');
same('strict caller, default parameter', outcome(function () { 'use strict'; return (function me(a = (me = 1)) {})(); }), 'TypeError');

// The message and the kind of the error.
(function () {
	var error;
	try { (function me() { 'use strict'; me = 1; })(); } catch (e) { error = e; }
	check('an Error object', error instanceof TypeError && Object.prototype.toString.call(error) === '[object Error]');
	same('message', error.message, 'Assignment to constant variable.');
	check('stack names the function', String(error.stack).indexOf('at me') > 0, error.stack);
})();

// Another binding of the name inside the function hides its own name, and is written.
(function () {
	'use strict';
	same('parameter', (function me(me) { me = 3; return me; })(1), 3);
	same('var', (function me() { var me; me = 3; return me; })(), 3);
	same('var starts undefined', (function me() { var me; return me; })(), undefined);
	same('let', (function me() { let me = 1; me = 3; return me; })(), 3);
	same('inner function', (function me() { function me() {} me = 3; return me; })(), 3);
	same('block let', (function me() { { let me = 1; me = 3; } return typeof me; })(), 'function');
	same('catch', (function me() { try { throw 1; } catch (me) { me = 3; return me; } })(), 3);
	same('for let', (function me() { var last; for (let me of [1, 2]) { me = me * 2; last = me; } return last; })(), 4);
	same('declaration', (function () { function me() { me = 3; } me(); return me; })(), 3);
	same('named by its variable', (function () { var me = function () { me = 3; }; me(); return me; })(), 3);
	same('object method', (function () { var me = 1; ({ me() { me = 3; } }).me(); return me; })(), 3);
	same('const', outcome(function me() { const me = 1; me = 3; }), 'TypeError');
	same('class own name', outcome(function () { return new (class me { m() { me = 1; } })().m(); }), 'TypeError');
})();
same('eval var hides it', (function me() { eval('var me = 2'); me = 3; return me; })(), 3);
same('with hides it', (0, eval)('(function me() { var o = { me: 1 }; with (o) { me = 3; } return o.me + typeof me; })()'), '3function');
same('sloppy typeof and delete', (0, eval)('(function me() { return typeof me + delete me + typeof me; })()'), 'functionfalsefunction');

// A target that is a call is evaluated, then is a ReferenceError object (sloppy code only; strict code may refuse it when read).
['f() = 1', 'f() += 1', 'f()++', '--f()', 'for (f() in { a: 1 });', 'for (f() of [1]);'].forEach(function (text) {
	same('call target ' + text, outcome(function () { return (0, eval)('var f = function () { return 1; }; ' + text); }), 'ReferenceError');
});

// Async functions: the promise is rejected with the error.
var results = [];
function keep(what, promise, want) {
	results.push(promise.then(function (value) { return String(value); }, function (e) {
		return e instanceof Error ? e.constructor.name : 'thrown ' + typeof e;
	}).then(function (got) { same(what, got, want); }));
}
keep('async strict', (async function me() { 'use strict'; me = 1; })(), 'TypeError');
keep('async sloppy', (async function me() { me = 1; return typeof me; })(), 'function');
keep('async strict after await', (async function me() { 'use strict'; await 0; me += 1; })(), 'TypeError');
keep('async generator strict', (async function* me() { 'use strict'; me = 1; yield 1; })().next(), 'TypeError');
keep('async generator sloppy', (async function* me() { me = 1; yield typeof me; })().next().then(function (r) { return r.value; }), 'function');
Promise.all(results).then(function () { same('async results', results.length, 5); print('done'); });

// Many times, so that every compiler of the engine meets it.
var strictly = function me(on) { 'use strict'; if (on) me = 1; return typeof me; }, count = 0, turn;
for (turn = 0; turn < 20000; turn++) if (outcome(function () { return strictly(turn % 2); }) === (turn % 2 ? 'TypeError' : 'function')) count++;
same('many times', count, 20000);
JS

# The interpreter alone, then the baseline compiler, then the optimizing one.
for jit in 0 1 2; do
	output=$(BROWSER_JIT=$jit timeout 120 "$browser" --js "$work/own-name.js" 2>&1)
	code=$?
	if [ "$code" -eq 0 ] && [ "$output" = done ]; then
		echo "PASS own-name jit $jit"
	else
		printf '%s\n' "$output"
		echo "FAIL own-name jit $jit (exit $code)"
		status=1
	fi
done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
