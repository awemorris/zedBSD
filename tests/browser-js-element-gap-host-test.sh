#!/bin/sh
# Checks indices far apart (vm/object.c, object_index_is_near) on the Linux
# host with browser --js: indices that double, as the flags of an enumeration
# do, take no memory for what is between them, and the objects and arrays mean
# the same, with the just-in-time compilers and without.
# Last line: browser-js-element-gap-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-element-gap-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-element-gap}
name=browser-js-element-gap-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

cat > "$work/gap.js" <<'JS'
function same(what, got, want) { if (got !== want) print('FAIL ' + what + ': got ' + String(got) + ', want ' + String(want)); }
function below(what, got, most) { if (!(got < most)) print('FAIL ' + what + ': ' + got + ', want below ' + most); }
function live() { gc(); return heapstats().live_bytes; }

// The flags of an enumeration, both ways: 60 of them, each up to bit 30.
var all = [], i, k, before = live();
for (k = 0; k < 60; k++) {
	var flags = {};
	for (i = 0; i < 31; i++)
		flags[flags['F' + i] = 1 << i] = 'F' + i;
	all.push(flags);
}
below('bytes of 60 enumerations', live() - before, 4 * 1024 * 1024);
same('a low bit', all[59][8], 'F3');
same('a high bit', all[59][1 << 30], 'F30');
same('no key between', all[59][(1 << 20) + 1], undefined);
same('the order of the keys', Object.keys(all[0]).slice(9, 33).join(), Array.from({length: 22}, (_, b) => 1 << (b + 9)).join() + ',F0,F1');

// An array of the same: its length and its order.
var a = [];
before = live();
for (i = 0; i < 28; i++)
	a[1 << i] = i;
below('bytes of the array', live() - before, 1024 * 1024);
same('the length', a.length, (1 << 27) + 1);
same('the elements in order', a.reduce((text, value) => text + value + ' ', ''), Array.from({length: 28}, (_, b) => b + ' ').join(''));
a.length = 1025;
same('a shorter one', Object.keys(a).join(), '1,2,4,8,16,32,64,128,256,512,1024');
a[1025] = 'next';
same('it grows on', a.length + a[1025], '1026next');

// What is filled in order, from the end, or in steps stays an ordinary array.
var up = [], down = new Array(50000), step = {}, count = 200000;
for (i = 0; i < count; i++) up[i] = i;
for (i = 49999; i >= 0; i--) down[i] = i;
for (i = 0; i < 100000; i += 100) step[i] = i;
same('in order', up.length + up[count - 1], 2 * count - 1);
same('from the end', down.length + down[0] + down[49999], 99999);
same('in steps', Object.keys(step).length + step[99900], 100900);
print('done');
JS

for jit in on off; do
	[ "$jit" = on ] && value=1 || value=0
	output=$(BROWSER_JIT=$value timeout 120 "$browser" --js "$work/gap.js" 2>&1)
	code=$?
	printf '%s\n' "$output"
	if [ "$code" -eq 0 ] &&
	    ! printf '%s\n' "$output" | grep -q '^FAIL' &&
	    printf '%s\n' "$output" | grep -qx 'done'; then
		echo "PASS jit-$jit"
	else
		echo "FAIL jit-$jit (exit $code)"
		status=1
	fi
done
if [ "$status" -eq 0 ]; then echo "$name: PASS"; else echo "$name: FAIL"; fi
exit "$status"
