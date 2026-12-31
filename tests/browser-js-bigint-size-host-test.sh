#!/bin/sh
# Checks the largest BigInt (vm/bigint.c) on the Linux host with browser --js:
# a product, a power, a shift, a sum or a difference of more than 2^24 bits is
# a RangeError before the time and the memory it would take, one of 2^24 bits
# is made, and a power of a power of two is made at once.
# Last line: browser-js-bigint-size-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-bigint-size-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-bigint-size}
name=browser-js-bigint-size-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# The script: it prints a FAIL line for what is wrong, and "done" at its end.
cat > "$work/bigint-size.js" <<'JS'
function same(what, got, want) { if (got !== want) print('FAIL ' + what + ': got ' + String(got) + ', want ' + String(want)); }

// What a computation is: "ok" when its answer is the one wanted, or the error's text.
function outcome(what, f, want) {
	var got;
	try { got = f(); } catch (e) { got = e.name + ': ' + e.message; }
	same(what, got, want);
}
var LARGE = 'RangeError: Maximum BigInt size exceeded';

// The bits of the largest BigInt, and the largest power of two.
var BITS = 16777216n;
var top = 1n << (BITS - 1n);
var half = 1n << (BITS / 2n);
function bit(x, at) { return (x >> at) & 1n; }

// A power whose answer is too large, however large its base is.
outcome('power of a power', () => (2n ** 2097152n) ** 2097152n, LARGE);
outcome('power, large exponent', () => 3n ** 16777216n, LARGE);
outcome('power, exponent of two limbs', () => 3n ** (1n << 40n), LARGE);
outcome('power, past the size by a part of the base', () => 3n ** 10600000n, LARGE);
outcome('power, negative base', () => (-7n) ** 16777216n, LARGE);
outcome('power of two, one bit too many', () => 2n ** BITS, LARGE);
outcome('power of four, one bit too many', () => 4n ** (BITS / 2n), LARGE);
outcome('power of a large power of two', () => half ** 2n, LARGE);

// Powers of two are made at once, to the last bit.
outcome('largest power of two', () => 2n ** (BITS - 1n) === top, true);
outcome('largest power of minus two', () => (-2n) ** (BITS - 1n) === -top, true);
outcome('even power of minus two', () => (-2n) ** (BITS - 2n) === top >> 1n, true);
outcome('power of 2^96', () => (1n << 96n) ** 1000n === 1n << 96000n, true);
outcome('small powers', () => [2n ** 0n, (-2n) ** 0n, (-2n) ** 3n, 4n ** 2n, 0n ** 9n, 1n ** (1n << 80n), (-1n) ** (1n << 80n), (-1n) ** 3n, 3n ** 5n, (-3n) ** 3n].join(), '1,1,-8,16,0,1,1,-1,243,-27');

// A product, to the last bit.
outcome('product', () => half * half, LARGE);
outcome('product, one bit too many', () => top * 2n, LARGE);
outcome('product, one bit too many in its last carry', () => (top + (top >> 1n)) * 3n, LARGE);
outcome('product of the largest size', () => bit((top >> 1n) * 3n, BITS - 1n), 1n);
outcome('product by zero', () => top * 0n, 0n);
outcome('repeated product', () => {
	var x = 3n << 16700000n, factor = 1n << 10000n;
	for (;;) x *= factor;
}, LARGE);

// A shift to the left, and one to the right by a negative count.
outcome('shift', () => top << 1n, LARGE);
outcome('shift, both large', () => half << (BITS / 2n), LARGE);
outcome('shift right by a negative count', () => half >> -(BITS / 2n), LARGE);
outcome('shift of the largest size', () => half << (BITS / 2n - 1n) === top, true);
outcome('shift of zero', () => 0n << (1n << 70n), 0n);
outcome('shift by zero', () => top << 0n === top, true);

// A sum and a difference.
outcome('sum', () => top + top, LARGE);
outcome('difference', () => -top - top, LARGE);
outcome('sum of the largest size', () => bit(top + (top - 1n), 0n), 1n);
outcome('sum back to small', () => top - top, 0n);

// What was refused leaves the operands as they were.
outcome('operands', () => top === 1n << (BITS - 1n) && half === 1n << (BITS / 2n), true);
print('done');
JS

output=$(timeout 120 "$browser" --js "$work/bigint-size.js" 2>&1)
code=$?
if [ "$code" -eq 0 ] && [ "$output" = done ]; then
	echo "PASS bigint-size"
else
	printf '%s\n' "$output" | head -40
	echo "FAIL bigint-size (exit $code)"
	status=1
fi

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
