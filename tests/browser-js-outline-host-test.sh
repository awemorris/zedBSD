#!/bin/sh
# Checks the functions whose tree the parser gives back once their body is
# parsed (js_outline_body in js/scope.c) on the Linux host with browser --js:
# a script of many functions that are never called takes little memory, and
# what the scopes around such a function need of it is kept.
# Last line: browser-js-outline-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-outline-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-outline}
name=browser-js-outline-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# Runs one script with functions compiled at their first call, and with even those likely called at once compiled then (--lazy-all): both print what is expected.
run() {
	for how in "" --lazy-all; do
		output=$(timeout 60 "$browser" --js $how "$work/$1.js" 2>&1)
		if [ "$output" = "$2" ]; then
			echo "PASS $1 $how"
		else
			echo "FAIL $1 $how: got"
			printf '%s\n' "$output"
			status=1
		fi
	done
}

# Writes one script; PAD in it stands for a comment that makes a body long enough to be given back.
script() {
	sed 's|PAD|/* this comment only makes the body long enough to be given back after the parse */|g' > "$work/$1.js"
}

# The names a function takes of the code around it, through functions that were given back before it.
script names <<'JS'
var x = 'global';
function shadow() { PAD let x = 'a'; function inner() { PAD return typeof hoisted + x; var hoisted; } return inner(); }
function shared() { PAD let y = 1; var add = function () { PAD return function () { PAD y++; return y; }; }; add()(); return add()(); }
function parameters(p, q = () => { PAD return p + r; }, r = 3) { PAD return q(); }
function dead() { PAD var get = () => { PAD return z; }; try { get(); } catch (e) { return e.name; } let z = 5; }
var loop = [];
for (let i = 0; i < 3; i++) loop.push(function () { PAD return i; });
var named = function self(n) { PAD return n ? self(n - 1) + 1 : 0; };
print(shadow(), shared(), parameters(4), dead(), loop.map(f => f()).join(), named(3), typeof self);
JS
run names 'undefineda 3 7 ReferenceError 0,1,2 3 undefined'

# this, arguments, new.target and super of the function around arrow functions.
script arrows <<'JS'
var o = { v: 7, m() { PAD return (() => { PAD return [1].map(() => { PAD return this.v; })[0]; })(); } };
function Made() { PAD this.a = 1; var get = () => { PAD return () => { PAD return new.target === Made && this.a; }; }; this.r = get()(); }
function counts() { PAD var get = () => { PAD return arguments.length + arguments[0]; }; return get(9, 9, 9); }
var parent = { g() { PAD return 'p'; } };
var child = { __proto__: parent, g() { PAD return (() => { PAD return super.g() + 'c'; })(); } };
print(o.m(), new Made().r, counts(5, 6), child.g());
JS
run arrows '7 1 7 pc'

# The private names, the constructors, the fields and the own names of classes.
script classes <<'JS'
class A {
	#p = 3;
	static q = 4;
	static s = function () { PAD return this.q; };
	constructor() { PAD this.z = () => { PAD return this.#p + 1; }; }
	get() { PAD return (() => { PAD return this.#p; })(); }
	static has(o) { PAD return #p in o; }
}
class B extends A {
	constructor() { PAD var up = () => { PAD super(); }; up(); this.k = 2; }
	get() { PAD return (() => { PAD return super.get() + this.k; })(); }
}
function wrap() { PAD return class { #h = 1; m() { PAD return this.#h; } }; }
var C = class D { me() { PAD return D === C; } };
print(new A().get(), A.s(), A.has(new A()), A.has({}), new A().z(), new B().get(), new (wrap())().m(), new C().me());
JS
run classes '3 4 true false 4 5 1 true'

# A direct eval and a with statement after functions that were given back: the script is parsed again with every body.
script evals <<'JS'
function first() { PAD return outer; }
var outer = 1;
function direct() { PAD var here = 2; function inner() { PAD return here; } return eval('here + inner()'); }
function scoped() { PAD var here = 3; with ({ here: 8 }) { return (function () { PAD return here; })(); } }
print(first(), direct(), scoped());
JS
run evals '1 4 8'

# An early error in a body is found before the script runs, where it is.
script error <<'JS'
print('not run');
function bad() { PAD function inner() { PAD let twice; let twice; } }
JS
run error "SyntaxError: $work/error.js:2:220: Identifier 'twice' has already been declared"

# Twenty thousand functions that are never called: their text is 5 MB, and the process takes little more than without them.
awk 'BEGIN {
	print "var a = 1, b = 2;";
	for (i = 0; i < 20000; i++) {
		printf "function f%d(x, y) { var n = x + y * %d, m = [n, x, y, a, b]; ", i, i;
		print "for (var j = 0; j < m.length; j++) { if (m[j] > a && m[j] < b) { n += m[j] * j; } else { n -= m[j] ? 1 : 2; } } ";
		print "return { n: n, m: m, s: \"text\" + n + x + y }; }";
	}
	print "print(f1(1, 2).m.length);";
}' > "$work/many.js"
if [ -x /usr/bin/time ]; then
	output=$(/usr/bin/time -f %M -o "$work/many.rss" timeout 120 "$browser" --js "$work/many.js" 2>&1)
	taken=$(tail -n 1 "$work/many.rss")
	echo "many functions: $taken KiB"
	if [ "$output" = 5 ] && [ "$taken" -lt 131072 ]; then
		echo "PASS many"
	else
		echo "FAIL many: $output"
		status=1
	fi
else
	echo "FAIL many: no /usr/bin/time"
	status=1
fi

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
