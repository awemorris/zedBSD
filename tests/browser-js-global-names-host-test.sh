#!/bin/sh
# Checks the names a script declares at its top level (js/scope.c) on the
# Linux host with browser --js: their order, the names that may not be declared
# twice, those of eval code, and that the time to compile many of them grows
# with their number rather than with its square.
# Last line: browser-js-global-names-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-global-names-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-global-names}
name=browser-js-global-names-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# Runs a script and compares what it prints.
run() {
	output=$(timeout 120 "$browser" --js "$2" 2>&1)
	if [ "$output" = "$3" ]; then
		echo "PASS $1"
	else
		printf '%s\n' "$output" | head -10
		echo "FAIL $1"
		status=1
	fi
}

# The rules, by indirect eval, whose vars are the global object's.
cat > "$work/rules.js" <<'JS'
function same(what, got, want) { if (got !== want) print('FAIL ' + what + ': got ' + got + ', want ' + want); }
var run = eval;
function outcome(source) { try { run(source); } catch (e) { return e.name; } return 'ok'; }
function names(from, to, word) { var text = '', i; for (i = from; i < to; i++) text += word + ' n' + i + ' = ' + i + ';\n'; return text; }

// The global object gets the vars in source order, each once.
var before = Object.keys(globalThis).length;
same('vars', outcome(names(0, 300, 'var') + names(100, 200, 'var') + 'function n7() {} var n300;'), 'ok');
var made = Object.keys(globalThis).slice(before).filter(k => /^n\d+$/.test(k));
same('how many', made.length, 301);
same('order', made.filter(k => k !== 'n7').join(), Array.from({ length: 301 }, (v, i) => 'n' + i).filter(k => k !== 'n7').join());

// A name of many is still refused the second time.
var many = names(1000, 1200, 'let');
same('let twice', outcome(many + 'let n1100;'), 'SyntaxError');
same('let and const', outcome(many + 'const n1199 = 1;'), 'SyntaxError');
same('let and var', outcome(many + 'var n1000;'), 'SyntaxError');
same('var and let', outcome(names(1000, 1200, 'var') + 'let n1100;'), 'SyntaxError');
same('function and let', outcome('function n2000() {} let n2000;'), 'SyntaxError');
same('class and let', outcome(many + 'class n1050 {}'), 'SyntaxError');
same('let in a pattern', outcome(many + 'let [a, { b: n1051 }] = [1, {}];'), 'SyntaxError');
same('all different', outcome(many + 'let n1200; class n1201 {} const { x: n1202 } = {};'), 'ok');

// Sloppy eval code in a function.
same('eval vars', (function () { eval(names(0, 100, 'var')); return n0 + n50 + n99; })(), 149);
same('eval let after var', (function () { try { eval(names(0, 100, 'var') + 'let n50;'); } catch (e) { return e.name; } return 'ok'; })(), 'SyntaxError');
same('names of one letter more', outcome('var q, qq, qqq; let qqqq;'), 'ok');
print('done');
JS
run rules "$work/rules.js" done

# A script's own let and const (an eval's stay in it), in one file as a page's script is.
awk 'BEGIN { for (i = 0; i < 500; i++) printf "let a%d = %d;\n", i, i; print "print(a0 + a499);" }' > "$work/lets.js"
run lets "$work/lets.js" 499
awk 'BEGIN { for (i = 0; i < 500; i++) printf "let a%d = %d;\n", i, i; print "var a250; print(1);" }' > "$work/conflict.js"
output=$(timeout 60 "$browser" --js "$work/conflict.js" 2>&1)
case $output in
*SyntaxError*) echo "PASS conflict" ;;
*) echo "FAIL conflict: $output"; status=1 ;;
esac

# 120000 names in a few times what 30000 take (the square would be sixteen times, and half a minute).
for word in var let; do
	awk -v word=$word 'BEGIN { for (i = 0; i < 120000; i++) printf "%s v%d=%d;\n", word, i, i; print "print(v119999);" }' > "$work/many-$word.js"
	started=$(date +%s)
	run "many $word" "$work/many-$word.js" 119999
	took=$(($(date +%s) - started))
	if [ "$took" -gt 8 ]; then
		echo "FAIL many $word: $took seconds"
		status=1
	fi
done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
