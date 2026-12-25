#!/bin/sh
# Checks Annex B.3.2.1 block-level function declarations named "arguments" in
# sloppy function code (and B.3.2.2 global / B.3.2.3 eval) on the Linux host
# using --run.
# Last line: browser-js-annexb-arguments-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-annexb-arguments-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-annexb-arguments}
name=browser-js-annexb-arguments-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

cat > "$work/annexb-arguments.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>annex b arguments</title>
<script>
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + String(got) + ', want ' + String(want));
	}
}

/* 1. Arrow function with unexecuted block: must not declare var arguments = undefined. */
(function () {
	var res = (() => {
		var before = Object.prototype.toString.call(arguments);
		if (false) {
			function arguments() { return 1; }
		}
		var after = Object.prototype.toString.call(arguments);
		return before + '|' + after;
	})();
	check('arrow-if-false', res, '[object Arguments]|[object Arguments]');
})();

/* 2. Arrow function with executed block: sees outer arguments before block, does not overwrite outer arguments. */
(function () {
	var res = (() => {
		var before = Object.prototype.toString.call(arguments);
		var inside;
		{
			function arguments() { return 99; }
			inside = arguments();
		}
		return before + '|' + inside;
	})();
	check('arrow-exec-before-and-inside', res, '[object Arguments]|99');
	check('arrow-exec-outer-intact', Object.prototype.toString.call(arguments), '[object Arguments]');
})();

/* 3. Arrow function with explicit var arguments: block function writes to that var. */
(function () {
	var res = (() => {
		var arguments;
		var before = typeof arguments;
		{
			function arguments() { return 55; }
		}
		return before + '|' + arguments();
	})();
	check('arrow-explicit-var', res, 'undefined|55');
})();

/* 4. Normal function with executed block: arguments object before block, function after block. */
(function () {
	var before = Object.prototype.toString.call(arguments);
	var inside;
	{
		function arguments() { return 42; }
		inside = arguments();
	}
	check('func-exec-before', before, '[object Arguments]');
	check('func-exec-inside', inside, 42);
	check('func-exec-after', typeof arguments + '|' + arguments(), 'function|42');
})();

/* 5. Normal function with unexecuted block: arguments remains the arguments object. */
(function () {
	if (false) {
		function arguments() { return 10; }
	}
	check('func-if-false', Object.prototype.toString.call(arguments), '[object Arguments]');
})();

/* 6. Normal function without outer arguments reference: must not pollute globalThis.arguments. */
globalThis.arguments = 'keep';
(function () {
	{
		function arguments() { return 20; }
	}
})();
check('func-no-global-leak', globalThis.arguments, 'keep');
delete globalThis.arguments;

/* 7. Parameter named arguments blocks Annex B hoisting. */
(function (arguments) {
	{
		function arguments() { return 7; }
	}
	check('func-param-blocks', arguments, 123);
})(123);

/* 8. Direct eval observes the assigned block function. */
(function () {
	{
		function arguments() { return 88; }
	}
	check('func-direct-eval', eval('arguments()'), 88);
})();

/* 9. Sloppy direct eval inside a function (B.3.2.3): no exception for arguments. */
(function () {
	eval('{ function arguments() { return 66; } }');
	check('eval-exec', arguments(), 66);
})();
</script>
<script>
/* 10. Global code (B.3.2.2): no exception for arguments. */
var globalBefore = ('arguments' in globalThis) + '|' + typeof arguments;
if (false) {
	function arguments() { return 77; }
}
check('global-b322-hoist', globalBefore, 'true|undefined');
</script>
<script>
{
	function arguments() { return 77; }
}
check('global-b322-exec', typeof globalThis.arguments + '|' + globalThis.arguments(), 'function|77');
</script>
HTML

timeout 60 "$browser" --run "$work/annexb-arguments.html" > "$work/annexb-arguments.out" 2>&1
grep -E '^(PASS|FAIL) ' "$work/annexb-arguments.out" > "$work/annexb-arguments.got" || true
cat "$work/annexb-arguments.got"

if [ ! -s "$work/annexb-arguments.got" ] || grep -q '^FAIL ' "$work/annexb-arguments.got"; then
	failed=1
fi

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
