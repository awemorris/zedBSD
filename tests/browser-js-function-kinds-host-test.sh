#!/bin/sh
# Checks the constructors GeneratorFunction, AsyncFunction and AsyncGeneratorFunction on the Linux host: their
# properties and how they are reached, the functions they make from source text, and that a policy without
# 'unsafe-eval' refuses them as it does Function.
# Last line: browser-js-function-kinds-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-function-kinds-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-function-kinds}
name=browser-js-function-kinds-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# The script: it prints a FAIL line for what is wrong, and "done" at its end.
cat > "$work/kinds.js" <<'JS'
function same(what, got, want) { if (got !== want) print('FAIL ' + what + ': got ' + String(got) + ', want ' + String(want)); }
function thrown(f) { try { f(); return 'nothing'; } catch (e) { return e.constructor.name; } }
function flags(object, key) {
	var d = Object.getOwnPropertyDescriptor(object, key);
	return d ? [d.writable, d.enumerable, d.configurable].join() : 'none';
}

var samples = [
	['GeneratorFunction', function* () {}, 'function*'],
	['AsyncFunction', async function () {}, 'async function'],
	['AsyncGeneratorFunction', async function* () {}, 'async function*']
];
var made = {};
samples.forEach(function (sample) {
	var name = sample[0], prototype = Object.getPrototypeOf(sample[1]), F = prototype.constructor, f;
	made[name] = F;
	same(name + ' name', F.name, name);
	same(name + ' name flags', flags(F, 'name'), 'false,false,true');
	same(name + ' length', F.length, 1);
	same(name + ' length flags', flags(F, 'length'), 'false,false,true');
	same(name + ' inherits', Object.getPrototypeOf(F), Function);
	same(name + ' prototype', F.prototype, prototype);
	same(name + ' prototype flags', flags(F, 'prototype'), 'false,false,false');
	same(name + ' constructor flags', flags(prototype, 'constructor'), 'false,false,true');
	same(name + ' prototype inherits', Object.getPrototypeOf(prototype), Function.prototype);
	same(name + ' tag', prototype[Symbol.toStringTag], name);
	same(name + ' global', name in globalThis, false);
	same(name + ' source', F.toString(), 'function ' + name + '() { [native code] }');

	// What it makes, called and with new.
	f = F('a', 'b, c', 'return a + b + c');
	same(name + ' made text', f.toString(), sample[2] + ' anonymous(a,b, c\n) {\nreturn a + b + c\n}');
	same(name + ' made name', f.name, 'anonymous');
	same(name + ' made length', f.length, 3);
	same(name + ' made inherits', Object.getPrototypeOf(f), prototype);
	same(name + ' made instanceof', f instanceof F && f instanceof Function, true);
	same(name + ' new inherits', Object.getPrototypeOf(new F()), prototype);
	same(name + ' no arguments', F().toString(), sample[2] + ' anonymous(\n) {\n\n}');
	same(name + ' made is no constructor', thrown(function () { new f(); }), 'TypeError');
	same(name + ' syntax error', thrown(function () { F('return ]'); }), 'SyntaxError');
	same(name + ' argument error', thrown(function () { F({ toString: function () { throw new RangeError(); } }, ''); }), 'RangeError');
});
same('Function', Function('a', 'return a')(3), 3);
same('Function text', Function('a', 'return a').toString(), 'function anonymous(a\n) {\nreturn a\n}');
same('Function made inherits', Object.getPrototypeOf(new Function()), Function.prototype);
same('Function made constructor', Function().constructor, Function);
same('await only in async', thrown(function () { Function('await 1'); }), 'SyntaxError');
same('global scope', (function () { var hidden = 1; return made.GeneratorFunction('return typeof hidden')().next().value; })(), 'undefined');
same('bound', Object.getPrototypeOf(made.AsyncFunction.bind(null, 'a')('return a')), made.AsyncFunction.prototype);

// They run: a generator's iterator, a promise, and an async generator's promises.
var g = made.GeneratorFunction('a', 'var b = yield a; return b * 2')(1);
same('generator yields', g.next().value, 1);
same('generator returns', g.next(4).value, 8);
var scope = { value: 7 }, holder = {};
var p = new made.AsyncFunction(['holder', 'scope'], 'with (scope) { holder.result = value }; holder.finished = true; return holder.result;')(holder, scope);
same('promise', p instanceof Promise, true);
same('runs until its first await', holder.finished + ' ' + holder.result, 'true 7');
var a = made.AsyncGeneratorFunction('a', 'yield await a; return 9')(5), values = [];
p.then(function (value) {
	values.push(value);
	return made.AsyncFunction('throw 3')().catch(function (e) { values.push(e); });
}).then(function () { return a.next(); }).then(function (r) {
	values.push(r.value);
	return a.next();
}).then(function (r) {
	values.push(r.value, r.done);
	same('results', values.join(), '7,3,5,9,true');
	print('done');
});
JS
output=$(timeout 60 "$browser" --js "$work/kinds.js" 2>&1)
if [ "$output" = done ]; then
	echo "PASS kinds"
else
	printf '%s\n' "$output"
	echo "FAIL kinds"
	status=1
fi

# The policy: each constructor throws an EvalError, as Function does, and what the page writes itself runs.
cat > "$work/policy.html" <<'HTML'
<!DOCTYPE html><meta http-equiv="Content-Security-Policy" content="script-src 'unsafe-inline'">
<script>
[function () {}, function* () {}, async function () {}, async function* () {}].forEach(function (f) {
	try {
		f.constructor('return 1');
		console.log('made ' + f.constructor.name);
	} catch (e) {
		console.log('refused ' + f.constructor.name + ' ' + e.name);
	}
});
</script>
HTML
output=$(timeout 60 "$browser" --run "$work/policy.html" 2>/dev/null | grep -E '^(made|refused) ')
if [ "$output" = "refused Function EvalError
refused GeneratorFunction EvalError
refused AsyncFunction EvalError
refused AsyncGeneratorFunction EvalError" ]; then
	echo "PASS policy"
else
	printf '%s\n' "$output"
	echo "FAIL policy"
	status=1
fi

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
