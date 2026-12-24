#!/bin/sh
# Checks that import() of a module that does not load gives a rejected promise and does not throw, on the Linux
# host: in a script of browser --js, which has no modules to load (js/tool.c), and in a page (bind/prelude/import.js).
# Last line: browser-js-import-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-import-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-import}
name=browser-js-import-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# The script: it prints a FAIL line for what is wrong, and "done" at its end.
cat > "$work/import.js" <<'JS'
function check(what, ok, detail) { if (!ok) print('FAIL ' + what + (detail === undefined ? '' : ': ' + detail)); }
function same(what, got, want) { check(what, got === want, 'got ' + String(got) + ', want ' + String(want)); }
var lines = 0;
function outcome(promise) {
	return promise.then(function () { return 'fulfilled'; }, function (e) { return e instanceof Error ? e.constructor.name : 'reason ' + String(e); });
}
function rejected(what, load, want) {
	var promise;
	try {
		promise = load();
	} catch (e) {
		check(what + ' does not throw', false, String(e));
		return Promise.resolve();
	}
	check(what + ' is a promise', promise instanceof Promise && Object.getPrototypeOf(promise) === Promise.prototype);
	return outcome(promise).then(function (got) { same(what, got, want); lines++; });
}
function thrown(what, load, want) {
	var got = 'none';
	try { load(); } catch (e) { got = String(e); }
	same(what, got, want);
}
var order = [];

// A module that does not load, and a specifier that does not become a string, reject the promise.
var all = [
	rejected('missing module', function () { return import('./no-such-module.js'); }, 'TypeError'),
	rejected('no value', function () { return import(undefined); }, 'TypeError'),
	rejected('symbol', function () { return import(Symbol('s')); }, 'TypeError'),
	rejected('toString throws', function () { return import({ toString: function () { throw 'mine'; } }); }, 'reason mine'),
	rejected('toString gives an object', function () { return import({ toString: function () { return {}; }, valueOf: function () { return {}; } }); }, 'TypeError'),
	rejected('strict arrow', () => { 'use strict'; return import('./no-such-module.js'); }, 'TypeError'),
	rejected('eval', function () { return eval('import("./no-such-module.js")'); }, 'TypeError'),
	rejected('async', async function () { return await import('./no-such-module.js'); }, 'TypeError')
];

// What evaluating the specifier's expression throws is thrown by the call: there is no promise yet.
thrown('expression throws', function () { import((function () { throw 'early'; })()); }, 'early');

// The rest of the script runs before the reactions, and each call is a promise of its own.
import('./no-such-module.js').catch(function () { order.push('reaction'); });
order.push('script');
var one = import('./no-such-module.js'), other = import('./no-such-module.js');
all.push(rejected('one', function () { return one; }, 'TypeError'), rejected('other', function () { return other; }, 'TypeError'));
check('a promise each', one !== other);
Promise.all(all).then(function () {
	same('order', order.join(), 'script,reaction');
	same('outcomes', lines, all.length);
	print('done');
});
JS

# The same script in a page, whose print writes to the console.
cat > "$work/import.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<script>function print(text) { console.log(text); }</script>
<script src="import.js"></script>
HTML

# Compares what a run wrote with what it must write.
judge() {
	if [ "$2" -eq 0 ] && [ "$3" = "$4" ]; then
		echo "PASS $1"
	else
		printf '%s\n' "$3"
		echo "FAIL $1 (exit $2)"
		status=1
	fi
}

# The interpreter alone, then the baseline compiler, then the optimizing one.
for jit in 0 1 2; do
	output=$(BROWSER_JIT=$jit timeout 120 "$browser" --js "$work/import.js" 2>&1)
	judge "script jit $jit" $? "$output" done
done

# The page.
output=$(timeout 120 "$browser" --run "$work/import.html" 2>&1)
judge page $? "$output" done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
