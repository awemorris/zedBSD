#!/bin/sh
# Checks JavaScript parser syntax rules and call-target evaluation on the Linux host:
# call expression assignment/update/for-in/for-of targets across contexts,
# contextual keyword "of" with let declarations and yield expressions,
# lexical "let" bindings inside destructuring patterns, and "arguments" shorthand
# in class static blocks and field initializers.
# Last line: browser-js-parser-syntax-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-parser-syntax-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-js-parser-syntax-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-js-parser-syntax.XXXXXX") || exit 1
fi
status=0

cat > "$work/parser-syntax.js" <<'JS'
function fail(what, detail) {
	print('FAIL ' + what + (detail === undefined ? '' : ': ' + detail));
}
function checkParseEval(what, code, expectOk) {
	var ok = true;
	try {
		(0, eval)('(function() {' + code + '\n})');
	} catch (e) {
		if (e instanceof SyntaxError)
			ok = false;
		else
			fail(what + ' (eval)', 'unexpected ' + String(e));
	}
	if (ok !== expectOk)
		fail(what + ' (eval)', 'expected ' + (expectOk ? 'accept' : 'reject') + ', got ' + (ok ? 'accept' : 'reject'));
}
function checkParseFunction(what, code, expectOk) {
	var ok = true;
	try {
		new Function(code);
	} catch (e) {
		if (e instanceof SyntaxError)
			ok = false;
		else
			fail(what + ' (Function)', 'unexpected ' + String(e));
	}
	if (ok !== expectOk)
		fail(what + ' (Function)', 'expected ' + (expectOk ? 'accept' : 'reject') + ', got ' + (ok ? 'accept' : 'reject'));
}
function checkBoth(what, code, expectOk) {
	checkParseEval(what, code, expectOk);
	checkParseFunction(what, code, expectOk);
}

// 1. Call expression assignment/update/for-in/for-of/destructuring forms across contexts.
var callForms = [
	['f() = x', 'f() = x', true],
	['f()++', 'f()++', true],
	['++f()', '++f()', true],
	['f() += x', 'f() += x', true],
	['f() &&= x', 'f() &&= x', false],
	['f() ||= x', 'f() ||= x', false],
	['f() ??= x', 'f() ??= x', false],
	['for (f() of y)', 'for (f() of y) {}', true],
	['for (f() in y)', 'for (f() in y) {}', true],
	['[f()] = [1]', '[f()] = [1]', false],
	['({a: f()} = {a: 1})', '({a: f()} = {a: 1})', false],
	['(f()) = x', '(f()) = x', true],
	['(f())++', '(f())++', true],
	['++(f())', '++(f())', true],
	['(f()) += x', '(f()) += x', true],
	['(f()) &&= x', '(f()) &&= x', false],
	['for ((f()) of y)', 'for ((f()) of y) {}', true],
	['for ((f()) in y)', 'for ((f()) in y) {}', true],
	['[(f())] = [1]', '[(f())] = [1]', false],
	['({a: (f())} = {a: 1})', '({a: (f())} = {a: 1})', false],
	['for ([f()] of y)', 'for ([f()] of y) {}', false],
	['for ({a: f()} of y)', 'for ({a: f()} of y) {}', false],
	['for ([(f())] of y)', 'for ([(f())] of y) {}', false]
];

var contexts = [
	['static_block', function (s) { return 'class C { static { ' + s + '; } }'; }],
	['strict_fn', function (s) { return '(function() { "use strict"; ' + s + '; })'; }],
	['sloppy_fn', function (s) { return '(function() { ' + s + '; })'; }]
];

for (var i = 0; i < callForms.length; i++) {
	var form = callForms[i];
	for (var j = 0; j < contexts.length; j++) {
		var ctx = contexts[j];
		checkBoth(form[0] + ' in ' + ctx[0], ctx[1](form[1]), form[2]);
	}
}

// Runtime checks for call targets: ReferenceError, exact f() call count, and RHS evaluation.
function checkRuntime(what, runner, expectErr, expectF, expectRhs) {
	var fCalls = 0;
	var rhsCalls = 0;
	var err = 'NONE';
	function f() {
		fCalls++;
		return 1;
	}
	function rhs() {
		rhsCalls++;
		return 2;
	}
	try {
		runner(f, rhs);
	} catch (e) {
		err = e instanceof ReferenceError ? 'ReferenceError' : String(e);
	}
	if (err !== expectErr || fCalls !== expectF || rhsCalls !== expectRhs) {
		fail(what, 'got err=' + err + ' f=' + fCalls + ' rhs=' + rhsCalls +
			' expected err=' + expectErr + ' f=' + expectF + ' rhs=' + expectRhs);
	}
}

var runtimeCases = [
	['f() = rhs()', 'f() = rhs();', 'ReferenceError', 1, 0],
	['(f()) = rhs()', '(f()) = rhs();', 'ReferenceError', 1, 0],
	['f() += rhs()', 'f() += rhs();', 'ReferenceError', 1, 0],
	['(f()) += rhs()', '(f()) += rhs();', 'ReferenceError', 1, 0],
	['f()++', 'f()++;', 'ReferenceError', 1, 0],
	['++f()', '++f();', 'ReferenceError', 1, 0],
	['(f())++', '(f())++;', 'ReferenceError', 1, 0],
	['++(f())', '++(f());', 'ReferenceError', 1, 0],
	['for (f() of [1,2])', 'for (f() of [1, 2]) {}', 'ReferenceError', 1, 0],
	['for (f() of [])', 'for (f() of []) {}', 'NONE', 0, 0],
	['for (f() in {a:1})', 'for (f() in {a: 1}) {}', 'ReferenceError', 1, 0],
	['for (f() in {})', 'for (f() in {}) {}', 'NONE', 0, 0],
	['for ((f()) of [1,2])', 'for ((f()) of [1, 2]) {}', 'ReferenceError', 1, 0],
	['for ((f()) in {a:1})', 'for ((f()) in {a: 1}) {}', 'ReferenceError', 1, 0]
];

for (var r = 0; r < runtimeCases.length; r++) {
	var rc = runtimeCases[r];
	checkRuntime('sloppy ' + rc[0], new Function('f', 'rhs', rc[1]), rc[2], rc[3], rc[4]);
	checkRuntime('strict ' + rc[0], new Function('f', 'rhs', '"use strict"; ' + rc[1]), rc[2], rc[3], rc[4]);
	checkRuntime('static ' + rc[0], new Function('f', 'rhs', 'class C { static { ' + rc[1] + ' } }'), rc[2], rc[3], rc[4]);
}

// 2. Contextual keyword "of" in let declarations and yield expressions.
checkBoth('let of = 1', 'let of = 1;', true);
checkBoth('strict let of = 1', '"use strict"; let of = 1;', true);
checkBoth('let of;', 'let of;', true);
checkBoth('let of newline = 1', 'let of\n= 1;', true);
checkBoth('let newline of = 1', 'let\nof = 1;', true);
checkBoth('let newline of()', 'let\nof();', false);
checkBoth('for (let of of [])', 'for (let of of []) {}', true);
checkBoth('for (let of in {})', 'for (let of in {}) {}', true);
checkBoth('for (let of = 0; of < 1; of++)', 'for (let of = 0; of < 1; of++) {}', true);
checkBoth('for (let of [])', 'for (let of []) {}', false);
checkBoth('for (let of x)', 'for (let of x) {}', false);
checkBoth('for (of of [])', 'for (of of []) {}', true);
checkBoth('for (of in {})', 'for (of in {}) {}', true);
checkBoth('for (let in {})', 'for (let in {}) {}', true);
checkBoth('yield of', 'function* g() { yield of; }', true);
checkBoth('yield of + 1', 'function* g() { yield of + 1; }', true);
checkBoth('yield* of', 'function* g() { yield* of; }', true);
checkBoth('for (x of yield of)', 'function* g() { for (var x of yield of) {} }', true);
checkBoth('for (var x = yield in {})', 'function* g() { for (var x = yield in {}) {} }', true);
checkBoth('yield newline of', 'function* g() { yield\nof; }', true);

(function () {
	let of = 41;
	function* g() {
		let of = 42;
		yield of;
	}
	var got = g().next().value;
	if (of !== 41 || got !== 42)
		fail('let of / yield of runtime', 'got ' + of + ', ' + got);
})();

// 3. Lexical "let" bindings in destructuring patterns and "arguments" in static blocks / fields.
checkBoth('let [let] = [1]', 'let [let] = [1];', false);
checkBoth('const {a: let} = {a: 1}', 'const {a: let} = {a: 1};', false);
checkBoth('let {let} = {let: 1}', 'let {let} = {let: 1};', false);
checkBoth('let let = 1', 'let let = 1;', false);
checkBoth('const [a, [let]] = [1, [2]]', 'const [a, [let]] = [1, [2]];', false);
checkBoth('let [...let] = []', 'let [...let] = [];', false);
checkBoth('let {...let} = {}', 'let {...let} = {};', false);
checkBoth('let [let = 1] = []', 'let [let = 1] = [];', false);
checkBoth('const {a: {b: [c, let]}} = x', 'const {a: {b: [c, let]}} = x;', false);
checkBoth('for (let [let] of [])', 'for (let [let] of []) {}', false);
checkBoth('for (const {a: let} in {})', 'for (const {a: let} in {}) {}', false);
checkBoth('sloppy var [let] = [1]', 'var [let] = [1];', true);
checkBoth('strict var [let] = [1]', '"use strict"; var [let] = [1];', false);
checkBoth('sloppy let [a = let] = []', 'let [a = let] = [];', true);
checkBoth('sloppy let {[let]: a} = {}', 'let {[let]: a} = {};', true);
checkBoth('strict let {let: a} = {}', '"use strict"; let {let: a} = {};', true);

checkBoth('static { ({arguments}); }', 'class C { static { ({arguments}); } }', false);
checkBoth('static { var x = {arguments}; }', 'class C { static { var x = {arguments}; } }', false);
checkBoth('static { () => ({arguments}); }', 'class C { static { () => ({arguments}); } }', false);
checkBoth('static { arguments; }', 'class C { static { arguments; } }', false);
checkBoth('field {arguments}', 'class C { x = {arguments}; }', false);
checkBoth('field () => ({arguments})', 'class C { x = () => ({arguments}); }', false);
checkBoth('static { var x = {arguments: 1}; }', 'class C { static { var x = {arguments: 1}; } }', true);
checkBoth('static { this.arguments; }', 'class C { static { this.arguments; } }', true);
checkBoth('static { ({arguments() {}}); }', 'class C { static { ({arguments() {}}); } }', true);
checkBoth('static { function f() { return {arguments}; } }', 'class C { static { function f() { return {arguments}; } } }', true);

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
	output=$(BROWSER_JIT=$jit timeout 120 "$browser" --js "$work/parser-syntax.js" 2>&1)
	judge "script jit $jit" $? "$output" done
done

# Classic script and module parse checks via --dump=ast and --dump=ast --module.
check_ast() {
	label=$1
	mode=$2
	expect=$3
	code=$4
	printf '%s\n' "$code" > "$work/case.js"
	if [ "$mode" = "module" ]; then
		"$browser" --dump=ast --module "$work/case.js" >/dev/null 2>&1
	else
		"$browser" --dump=ast "$work/case.js" >/dev/null 2>&1
	fi
	rc=$?
	if [ "$expect" = "accept" ] && [ "$rc" -eq 0 ]; then
		return
	fi
	if [ "$expect" = "reject" ] && [ "$rc" -ne 0 ]; then
		return
	fi
	echo "FAIL ast $mode $label (expect=$expect rc=$rc)"
	status=1
}

for mode in classic module; do
	check_ast "call_assign" "$mode" accept "f() = x;"
	check_ast "call_postinc" "$mode" accept "f()++;"
	check_ast "call_preinc" "$mode" accept "++f();"
	check_ast "call_addassign" "$mode" accept "f() += x;"
	check_ast "call_andassign" "$mode" reject "f() &&= x;"
	check_ast "call_orassign" "$mode" reject "f() ||= x;"
	check_ast "call_nullishassign" "$mode" reject "f() ??= x;"
	check_ast "call_forof" "$mode" accept "for (f() of y) {}"
	check_ast "call_forin" "$mode" accept "for (f() in y) {}"
	check_ast "call_arrdestr" "$mode" reject "[f()] = [1];"
	check_ast "call_objdestr" "$mode" reject "({a: f()} = {a: 1});"
	check_ast "paren_call_assign" "$mode" accept "(f()) = x;"
	check_ast "paren_call_postinc" "$mode" accept "(f())++;"
	check_ast "paren_call_preinc" "$mode" accept "++(f());"
	check_ast "paren_call_addassign" "$mode" accept "(f()) += x;"
	check_ast "paren_call_andassign" "$mode" reject "(f()) &&= x;"
	check_ast "paren_call_forof" "$mode" accept "for ((f()) of y) {}"
	check_ast "paren_call_forin" "$mode" accept "for ((f()) in y) {}"
	check_ast "paren_call_arrdestr" "$mode" reject "[(f())] = [1];"
	check_ast "paren_call_objdestr" "$mode" reject "({a: (f())} = {a: 1});"
	check_ast "let_of" "$mode" accept "let of = 1;"
	check_ast "yield_of" "$mode" accept "function* g() { yield of; }"
	check_ast "let_arr_let" "$mode" reject "let [let] = [1];"
	check_ast "const_obj_let" "$mode" reject "const {a: let} = {a: 1};"
	check_ast "static_shorthand_arguments" "$mode" reject "class C { static { ({arguments}); } }"
done

# Page execution check (single and --threads).
cat > "$work/page.html" <<'HTML'
<!doctype html>
<meta charset="utf-8">
<script>
var ok = true;
var fCalls = 0;
var rhsCalls = 0;
function f() { fCalls++; return 1; }
function rhs() { rhsCalls++; return 2; }
try {
	class C { static { f() = rhs(); } }
	ok = false;
} catch (e) {
	if (!(e instanceof ReferenceError) || fCalls !== 1 || rhsCalls !== 0)
		ok = false;
}
let of = 7;
function* g() { yield of; }
if (g().next().value !== 7)
	ok = false;
try { new Function('let [let] = [1]'); ok = false; } catch (e) { if (!(e instanceof SyntaxError)) ok = false; }
try { new Function('class C { static { ({arguments}); } }'); ok = false; } catch (e) { if (!(e instanceof SyntaxError)) ok = false; }
console.log(ok ? 'PAGE_OK' : 'PAGE_FAIL');
</script>
HTML

for mode in "" "--threads"; do
	label="page single"
	if [ -n "$mode" ]; then
		label="page threads"
	fi
	output=$(timeout 60 "$browser" --run --settle-ms=500 $mode "$work/page.html" 2>&1)
	rc=$?
	if [ "$rc" -eq 0 ] && printf '%s\n' "$output" | grep -q 'PAGE_OK'; then
		echo "PASS $label"
	else
		printf '%s\n' "$output"
		echo "FAIL $label (exit $rc)"
		status=1
	fi
done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
