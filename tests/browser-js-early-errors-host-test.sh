#!/bin/sh
# Checks JavaScript early syntax errors and identifier character rules on the Linux host:
# import() targets, logical assignment LHS, labeled functions in single-statement positions,
# generator declarations in if/labeled statements, yield* after newline, assignment in for-in/for-of heads,
# super private access, await shorthand in static blocks, strict-body function names,
# trailing comma after object rest, async arrow rest parameters, yield/await in parameters,
# Unicode ID_Start/ID_Continue in lexer and RegExp named groups.
# Last line: browser-js-early-errors-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-early-errors-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-js-early-errors-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-js-early-errors.XXXXXX") || exit 1
fi
status=0

cat > "$work/early-errors.js" <<'JS'
function fail(what, detail) {
	print('FAIL ' + what + (detail === undefined ? '' : ': ' + detail));
}
function expectSyntaxError(what, code) {
	try {
		new Function(code);
		fail(what, 'expected SyntaxError, parsed cleanly');
	} catch (e) {
		if (!(e instanceof SyntaxError))
			fail(what, 'expected SyntaxError, got ' + String(e));
	}
}
function expectValidParse(what, code) {
	try {
		new Function(code);
	} catch (e) {
		fail(what, 'expected valid parse, got ' + String(e));
	}
}
function expectRegExpError(what, pattern, flags) {
	try {
		new RegExp(pattern, flags);
		fail(what, 'expected SyntaxError, compiled cleanly');
	} catch (e) {
		if (!(e instanceof SyntaxError))
			fail(what, 'expected SyntaxError, got ' + String(e));
	}
}
function expectRegExpValid(what, pattern, flags) {
	try {
		new RegExp(pattern, flags);
	} catch (e) {
		fail(what, 'expected valid RegExp, got ' + String(e));
	}
}

// 1. import() as assignment / update / for-in / for-of target.
expectSyntaxError('import() assign', "import('a') = 1");
expectSyntaxError('import() paren assign', "(import('a')) = 1");
expectSyntaxError('import() update prefix', "++import('a')");
expectSyntaxError('import() update postfix', "import('a')++");
expectSyntaxError('import() compound assign', "import('a') += 1");
expectSyntaxError('import() for-in', "for (import('a') in {}) {}");
expectSyntaxError('import() for-of', "for (import('a') of []) {}");
// Negative / non-target cases:
expectValidParse('sloppy call assign', "function f() {} f() = 1");
expectValidParse('import() member assign', "import('a').x = 1");
expectValidParse('import() rhs', "var p = import('a');");

// 2. Logical assignment with call LHS.
expectSyntaxError('call &&=', "f() &&= 1");
expectSyntaxError('call ||=', "f() ||= 1");
expectSyntaxError('call ??=', "f() ??= 1");
expectSyntaxError('paren call &&=', "(f()) &&= 1");
expectSyntaxError('paren call ||=', "(f()) ||= 1");
expectSyntaxError('paren call ??=', "(f()) ??= 1");
// Negative / non-target cases:
expectValidParse('sloppy call =', "f() = 1");
expectValidParse('sloppy call +=', "f() += 1");
expectValidParse('member logical assign', "var o = { a: 0 }; (o.a) &&= 1; o.a ||= 2; o.a ??= 3;");

// 3. Labeled function declaration in if, loop, and with bodies.
expectSyntaxError('if labeled fn', "if (x) l: function f() {}");
expectSyntaxError('if nested labeled fn', "if (x) a: b: function f() {}");
expectSyntaxError('else labeled fn', "if (x) ; else l: function f() {}");
expectSyntaxError('while labeled fn', "while (0) l: function f() {}");
expectSyntaxError('do-while labeled fn', "do l: function f() {} while (0)");
expectSyntaxError('for labeled fn', "for (;;) l: function f() {}");
expectSyntaxError('for-in labeled fn', "for (var k in {}) l: function f() {}");
expectSyntaxError('for-of labeled fn', "for (var k of []) l: function f() {}");
expectSyntaxError('with labeled fn', "with ({}) l: function f() {}");
// Negative / non-target cases:
expectValidParse('sloppy top-level labeled fn', "l: function f() {}");
expectValidParse('sloppy if block labeled fn', "if (true) { l: function f() {} }");
expectValidParse('loop labeled block', "for (var i = 0; i < 1; i++) l: { break l; }");

// 4. Generator declaration in if branch or labeled statement.
expectSyntaxError('if generator', "if (x) function* g() {}");
expectSyntaxError('else generator', "if (x) ; else function* g() {}");
expectSyntaxError('labeled generator', "l: function* g() {}");
// Negative / non-target cases:
expectValidParse('sloppy if plain fn', "if (true) function f() {}");
expectValidParse('sloppy labeled plain fn', "l: function f() {}");
expectValidParse('if block generator', "if (true) { function* g() {} }");

// 5. Line terminator between yield and *.
expectSyntaxError('yield newline star', "function* g() { yield\n* 1; }");
expectSyntaxError('async gen yield newline star', "async function* g() { yield\n* 1; }");
// Negative / non-target cases:
expectValidParse('yield star same line', "function* g() { yield * [1, 2]; }");
expectValidParse('yield star then newline', "function* g() { yield *\n[1, 2]; }");
expectValidParse('bare yield then newline', "function* g() { yield\n1; }");

// 6. Assignment expression in for-in / for-of head.
expectSyntaxError('for-in bare assign', "for (a = 0 in {}) {}");
expectSyntaxError('for-of bare assign', "for (a = 0 of []) {}");
expectSyntaxError('for-in destructuring assign', "for ({a} = {} in {}) {}");
// Negative / non-target cases:
expectValidParse('sloppy for-in var init', "for (var a = 0 in {}) {}");
expectValidParse('for-of object default', "for ({a = 0} of [{}]) {}");
expectValidParse('for-of array default', "for ([a = 0] of [[]]) {}");

// 7. Private field access on super.
expectSyntaxError('super.#x', "class C extends B { #x; m() { return super.#x; } }");
expectSyntaxError('super.#x()', "class C extends B { #x() {} m() { return super.#x(); } }");
// Negative / non-target cases:
expectValidParse('super.x', "class C extends B { m() { return super.x; } }");
expectValidParse('super["#x"]', "class C extends B { m() { return super['#x']; } }");
expectValidParse('this.#x', "class C { #x = 1; m() { return this.#x; } }");

// 8. Shorthand await in class static block.
expectSyntaxError('static block ({ await })', "class C { static { ({ await }); } }");
expectSyntaxError('static block var { await }', "class C { static { var { await } = {}; } }");
// Negative / non-target cases:
expectValidParse('static block inner fn await', "class C { static { function f() { var { await } = { await: 1 }; return ({ await }); } } }");
expectValidParse('static block property key await', "class C { static { var x = { await: 1 }; } }");
expectValidParse('static block destructuring key await', "class C { static { var { await: x } = { await: 1 }; } }");

// 9. Strict-body function name restrictions.
expectSyntaxError('fn expr eval strict body', "(function eval() { 'use strict'; })");
expectSyntaxError('fn expr arguments strict body', "(function arguments() { 'use strict'; })");
expectSyntaxError('fn decl eval strict body', "function eval() { 'use strict'; }");
expectSyntaxError('fn decl arguments strict body', "function arguments() { 'use strict'; }");
expectSyntaxError('fn decl strict reserved body', "function package() { 'use strict'; }");
// Negative / non-target cases:
expectValidParse('sloppy fn decl eval', "function eval() {}");
expectValidParse('sloppy fn expr arguments', "(function arguments() {})");
expectValidParse('strict body normal name', "function f() { 'use strict'; }");

// 10. Trailing comma after object rest property in destructuring.
expectSyntaxError('object rest trailing comma assign', "({...a,} = {})");
expectSyntaxError('object rest trailing comma for-in', "for ({...a,} in {}) {}");
expectSyntaxError('object rest trailing comma for-of', "for ({...a,} of []) {}");
// Negative / non-target cases:
expectValidParse('object literal spread trailing comma', "var o = {...{a: 1},};");
expectValidParse('object rest assign', "var a; ({...a} = {x: 1});");
expectValidParse('object prop and rest assign', "var a, b; ({x: a, ...b} = {x: 1, y: 2});");

// 11. Async arrow rest parameter restrictions.
expectSyntaxError('async arrow rest default', "async (...x = []) => {}");
expectSyntaxError('async arrow rest trailing comma', "async (...x,) => {}");
expectSyntaxError('async arrow rest not last', "async (...x, y) => {}");
// Negative / non-target cases:
expectValidParse('async call spread trailing comma', "async(...x,)");
expectValidParse('async call spread assign', "async(...x = [])");
expectValidParse('async arrow rest pattern inner default', "async (a, ...[b = 1]) => b");

// 12. yield and await in formal parameters.
expectSyntaxError('gen param yield', "function* g(x = yield 1) {}");
expectSyntaxError('async param await', "async function f(x = await 1) {}");
expectSyntaxError('async gen param yield', "async function* g(x = yield 1) {}");
expectSyntaxError('async gen param await', "async function* g(x = await 1) {}");
expectSyntaxError('gen method param yield', "class C { *m(x = yield 1) {} }");
expectSyntaxError('gen computed class key in param', "function* g(x = class { [yield 1]() {} }) {}");
expectSyntaxError('async computed class key in param', "async function f(x = class { [await 1]() {} }) {}");
expectSyntaxError('arrow param yield in gen', "function* g() { (a = yield 1) => {}; }");
expectSyntaxError('arrow param await in async', "async function f() { (a = await 1) => {}; }");
expectSyntaxError('async arrow param await', "async (await) => {}");
expectSyntaxError('async arrow param default await', "async (x = await) => {}");
expectSyntaxError('async arrow nested arrow param await', "async (a = (await) => {}) => {}");
expectSyntaxError('async arrow nested arrow ident await', "async (a = await => {}) => {}");
expectSyntaxError('async arrow nested arrow rest await', "async (a = (...await) => {}) => {}");
expectSyntaxError('async arrow single escaped await', "async \\u0061wait => {}");
// Negative / non-target cases:
expectValidParse('gen paren yield not arrow', "function* g() { (yield 1, 2); }");
expectValidParse('async await call with async arrow body', "async function f() { await g(async () => { await 1; }); }");
expectValidParse('gen yield before arrow', "function* g() { yield 1; (a => a)(2); }");
expectValidParse('gen param inner gen body', "function* g(x = function* () { yield 1; }) {}");
expectValidParse('async arrow param inner arrow body var await', "async (x = () => { var await; }) => {}");

// 13. Lexer Unicode ID_Start / ID_Continue.
expectSyntaxError('vertical tilde start', "var \u2e2f = 1;");
expectSyntaxError('vertical tilde continue', "var a\u2e2f = 1;");
expectSyntaxError('vertical tilde start escaped', "var \\u2e2f = 1;");
expectSyntaxError('vertical tilde continue escaped', "var a\\u2e2f = 1;");
expectSyntaxError('mongolian vowel separator', "var \u180e = 1;");
expectSyntaxError('combining mark start', "var \u0300 = 1;");
// Negative / non-target cases:
expectValidParse('greek id start and escaped', "var \u03b1 = 1; var \\u03b2 = 2;");
expectValidParse('zwnj and zwj continue', "var a\u200cb = 1; var c\u200dd = 2;");
expectValidParse('combining mark continue', "var a\u0300 = 1;");

// 14. RegExp named capture group Unicode ID_Start / ID_Continue.
expectRegExpError('regexp group non-id-start', '(?<\u2e2f>a)', '');
expectRegExpError('regexp group non-id-continue', '(?<a\u2e2f>a)', '');
expectRegExpError('regexp group zwnj start', '(?<\u200c>a)', '');
expectRegExpError('regexp group combining start u', '(?<\u0300>a)', 'u');
// Negative / non-target cases:
expectRegExpValid('regexp group mathematical digit surrogate', '(?<the\ud835\udfda>a)', '');
expectRegExpValid('regexp group surrogate escape pair', '(?<the\\ud835\\udfda>a)', '');
expectRegExpValid('regexp group zwnj zwj continue', '(?<a\\u200cb\\u200dd>a)', '');
expectRegExpValid('regexp group greek and dollar', '(?<$\\u03b1_1>a)', 'u');

print('done');
JS

judge() {
	if [ "$2" -eq 0 ] && [ "$3" = "$4" ]; then
		echo "PASS $1"
	else
		printf '%s\n' "$3"
		echo "FAIL $1 (exit $2)"
		status=1
	fi
}

for jit in 0 1 2; do
	output=$(BROWSER_JIT=$jit timeout 120 "$browser" --js "$work/early-errors.js" 2>&1)
	judge "script jit $jit" $? "$output" done
done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
