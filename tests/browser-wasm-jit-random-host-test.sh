#!/bin/sh
# Checks that the machine code of WebAssembly's functions gives what the
# interpreter gives on random modules of integers, floating-point numbers,
# globals, memory, calls and control (tests/wasm-jit-modules.py, run by tests/wasm-jit-run.c): the run with
# BROWSER_JIT_WASM=0 is compared byte for byte with the runs under four
# settings (every unit compiled at its first call; the same with instructions
# left to the step and entries refused; units compiled while their loops run; a
# small code memory that is flushed again and again).  Each setting passes when
# the lines are the interpreter's and at least 8 more units a module were given
# machine code than in the interpreter's run; the small code memory must also
# have been flushed.  SEED (1) is the first seed and
# COUNT (300) the number of modules.
# Last line: browser-wasm-jit-random-host-test: PASS or FAIL.
#   sh tests/browser-wasm-jit-random-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-${TMPDIR:-build/tmp}/browser-wasm-jit-random}
build=${MIKUSCAPE_LINUX_BUILD:-build/browser-linux}
library=$build/lib/libbrowser.so
directory=userland/desktop/libbrowser
name=browser-wasm-jit-random-host-test
seed=${SEED:-1}
count=${COUNT:-300}
mkdir -p "$out"
[ -f "$library" ] || { echo "$name: FAIL (no $library)"; exit 1; }
. ./tests/browser-host-heap.sh
heap_flags=$(browser_host_heap_flags "$build") || { echo "$name: FAIL (heap)"; exit 1; }

link=$(make -s -f apps/browser/linux/Makefile MIKUSCAPE_LINUX_BUILD="$build" -n \
    -W "$build/obj/userland/desktop/libbrowser/vm/object.o" "$library" 2>/dev/null |
    grep -- '-soname,libbrowser.so ')
[ -n "$link" ] || { echo "$name: FAIL (no link command for $library)"; exit 1; }
objects=
libraries=
for word in $link; do
	case $word in
	*.o) objects="$objects $word" ;;
	-L*|-l*|-Wl,-rpath*) libraries="$libraries $word" ;;
	esac
done

cc=${CC:-cc}
flags="-std=gnu17 -D_GNU_SOURCE -O2 -g -Wall -Wextra -Werror $heap_flags"
includes="-I. -Iapps/keiland/include -I$build/include -I$directory"
# shellcheck disable=SC2086
"$cc" $flags $includes tests/wasm-jit-run.c userland/tests/browser-threads/threads-posix.c \
    $objects $libraries -lpthread -lm -o "$out/run" ||
	{ echo "$name: FAIL (build)"; exit 1; }
/usr/bin/python3 -I tests/wasm-jit-modules.py "$seed" "$count" "$out/modules.txt" ||
	{ echo "$name: FAIL (modules)"; exit 1; }

# The settings of the machine code, by name.
settings() {
	case $1 in
	eager) echo "BROWSER_JIT_EAGER=1" ;;
	stress) echo "BROWSER_JIT_EAGER=1 BROWSER_JIT_STRESS_EXIT=7" ;;
	warm) echo "BROWSER_JIT_BASELINE=2 BROWSER_JIT_LOOP_WEIGHT=1" ;;
	flush) echo "BROWSER_JIT_EAGER=1 BROWSER_JIT_CODE_MAX=256K BROWSER_JIT_FLUSH_GAP_MS=0 BROWSER_JIT_WASM_SHARE=100" ;;
	esac
}
on="BROWSER_JIT=1 BROWSER_JIT_WASM=1 BROWSER_JIT_SEAL_BYTES=0"

# The count of a kind ("units", "enters" or "flushes") the runner wrote.
written() {
	awk -v kind="$2" '$1 == "units" { if (kind == "units") print $2; else if (kind == "enters") print $4; else print $6 }' \
	    "$1" | tail -1
}

# The interpreter's run, which the others are compared with.
env BROWSER_JIT_WASM=0 timeout 900 "$out/run" "$out/modules.txt" >"$out/base.txt" 2>"$out/base.log" ||
	{ echo "$name: FAIL (interpreter, see $out/base.txt)"; exit 1; }
base_units=$(written "$out/base.log" units)
[ -n "$base_units" ] || { echo "$name: FAIL (no count in $out/base.log)"; exit 1; }
lines=$(wc -l <"$out/base.txt")
traps=$(grep -c ' RuntimeError: \| RangeError: ' "$out/base.txt")
echo "interpreter: modules $count lines $lines trapped $traps units $base_units enters $(written "$out/base.log" enters)"

failed=0
for setting in eager stress warm flush; do
	# shellcheck disable=SC2046,SC2086
	env $on $(settings $setting) timeout 900 "$out/run" "$out/modules.txt" >"$out/$setting.txt" 2>"$out/$setting.log"
	status=$?
	units=$(written "$out/$setting.log" units)
	flushes=$(written "$out/$setting.log" flushes)
	echo "$setting: units ${units:-none} enters $(written "$out/$setting.log" enters) flushes ${flushes:-none}"
	if [ "$status" -ne 0 ]; then
		echo "$setting: the run ended with $status (see $out/$setting.txt and $out/$setting.log)"
		failed=1
	fi
	if ! cmp -s "$out/base.txt" "$out/$setting.txt"; then
		echo "$setting: the lines are not the interpreter's (first differences below)"
		diff "$out/base.txt" "$out/$setting.txt" | head -5
		failed=1
	fi
	if [ "${units:-0}" -lt $((base_units + count * 8)) ]; then
		echo "$setting: too few units were given machine code"
		failed=1
	fi
	if [ "$setting" = flush ] && [ "${flushes:-0}" -eq 0 ]; then
		echo "$setting: the code memory was never flushed"
		failed=1
	fi
done

[ "$failed" -eq 0 ] || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
