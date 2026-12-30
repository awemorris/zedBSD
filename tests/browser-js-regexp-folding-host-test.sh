#!/bin/sh
# Checks the simple case folding of regular expressions under i with u or v
# (js/regexp.c) on the Linux host with browser --js: the characters that only
# the case folding maps to one another match as literals, in classes, in
# ranges, in negated classes and in back references, and without u or v they
# do not.
# Last line: browser-js-regexp-folding-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-regexp-folding-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-regexp-folding}
name=browser-js-regexp-folding-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# The script: it prints a FAIL line for what is wrong, and "done" at its end.
cat > "$work/regexp-folding.js" <<'JS'
function same(what, got, want) { if (got !== want) print('FAIL ' + what + ': got ' + got + ', want ' + want); }

// Pairs that only the case folding maps to one another, and a range that holds one of the two.
var pairs = [
	['\u0390', '\u1FD3', '\\u0370-\\u03ff', '\\u1fd0-\\u1fd7'],
	['\u03B0', '\u1FE3', '\\u0370-\\u03ff', '\\u1fe0-\\u1fe7'],
	['\uFB05', '\uFB06', '\\ufb05', '\\ufb06']
];
var pair, flags, both, i;

for (pair of pairs) {
	for (flags of ['i', 'iu', 'iv']) {
		both = flags !== 'i';
		for (i = 0; i < 2; i++) {
			same(flags + ' literal ' + escape(pair[i]), new RegExp('^' + pair[i] + '$', flags).test(pair[1 - i]), both);
			same(flags + ' class ' + escape(pair[i]), new RegExp('^[' + pair[i] + ']$', flags).test(pair[1 - i]), both);
			same(flags + ' range ' + pair[2 + i], new RegExp('^[' + pair[2 + i] + ']$', flags).test(pair[1 - i]), both);
			same(flags + ' negated class ' + escape(pair[i]), new RegExp('^[^' + pair[i] + ']$', flags).test(pair[1 - i]), !both);
			same(flags + ' back reference ' + escape(pair[i]), new RegExp('^(.)\\1$', flags).test(pair[i] + pair[1 - i]), both);
			same(flags + ' itself ' + escape(pair[i]), new RegExp('^' + pair[i] + '$', flags).test(pair[i]), true);
		}
	}
}

// What the uppercase and the lowercase give is as it was.
same('sharp s', /^\u1E9E$/iu.test('\u00DF'), true);
same('sharp s without u', /^\u1E9E$/i.test('\u00DF'), false);
same('long s', /^\u017F$/iu.test('S'), true);
same('kelvin', /^[\u212A]$/iu.test('k'), true);
same('dotless i', /^\u0131$/iu.test('I'), false);
same('final sigma', /^\u03C2$/iu.test('\u03A3'), true);
same('iota with dialytika', /^\u03CA$/iu.test('\u0390'), false);
print('done');
JS

# The matcher and, when there is one, the compiled one.
for jit in 0 default; do
	if [ "$jit" = default ]; then
		output=$(unset BROWSER_JIT; timeout 60 "$browser" --js "$work/regexp-folding.js" 2>&1)
	else
		output=$(BROWSER_JIT=$jit timeout 60 "$browser" --js "$work/regexp-folding.js" 2>&1)
	fi
	code=$?
	if [ "$code" -eq 0 ] && [ "$output" = done ]; then
		echo "PASS regexp-folding jit $jit"
	else
		printf '%s\n' "$output" | head -40
		echo "FAIL regexp-folding jit $jit (exit $code)"
		status=1
	fi
done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
