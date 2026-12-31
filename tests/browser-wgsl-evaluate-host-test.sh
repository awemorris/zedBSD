#!/bin/sh
# Checks the values of the built-in functions of WGSL
# (libbrowser/wgsl/evaluate.c, evaluate-math.c and evaluate-pack.c) with the
# scalar arithmetic they use, under ASan and UBSan: every function with a
# value, the single precision numbers bit for bit, the domains and refusals,
# the check of the known arguments, the host's libm against its long double
# and random calls.
# --fuzz SECONDS runs libFuzzer for that long instead.
# Last line: browser-wgsl-evaluate-host-test: PASS or FAIL.
#   sh tests/browser-wgsl-evaluate-host-test.sh [--fuzz SECONDS] [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
fuzz=
if [ "${1:-}" = --fuzz ]; then
	fuzz=$2
	shift 2
fi
work=${1:-$root/build/tmp/browser-wgsl-evaluate-host-test}
name=browser-wgsl-evaluate-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-clang}
directory=userland/desktop/libbrowser
includes="-I. -I$directory"
cflags="-std=c11 -D_DEFAULT_SOURCE -DVM_HEAP_NEW=1 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -pthread"
tested="wgsl/evaluate.c wgsl/evaluate-math.c wgsl/evaluate-pack.c wgsl/scalar.c wgsl/half.c"
sources=
for source in $tested; do
	sources="$sources $directory/$source"
done

# The libFuzzer run: everything compiled for coverage.
if [ -n "$fuzz" ]; then
	mkdir -p "$work/corpus" || { echo "$name: FAIL (mkdir)"; exit 1; }
	if "$cc" $cflags $includes -fsanitize=fuzzer,address,undefined tests/browser-wgsl-evaluate-fuzz.c $sources -lm -o "$work/fuzz" 2>"$work/fuzz-build.log"; then
		ASAN_OPTIONS=detect_leaks=1 timeout $((fuzz + 120)) "$work/fuzz" -max_total_time="$fuzz" -max_len=512 \
			-artifact_prefix="$work/" "$work/corpus" >"$work/fuzz.log" 2>&1
		status=$?
		tail -3 "$work/fuzz.log"
		if [ $status -ne 0 ]; then
			echo "$name: FAIL (fuzzer, $work/fuzz.log)"
			exit 1
		fi
		echo "$name: PASS"
		exit 0
	fi
	echo "libFuzzer does not link here; running the random runs ten times over"
	times=10
else
	times=1
fi

"$cc" $cflags $includes tests/browser-wgsl-evaluate-host-test.c tests/browser-wgsl-evaluate-fuzz.c $sources -lm -o "$work/test" || {
	echo "$name: FAIL (build)"
	exit 1
}

ASAN_OPTIONS=detect_leaks=1 timeout 900 "$work/test" "$times"
status=$?
if [ $status -ne 0 ]; then
	echo "$name: FAIL"
fi
exit $status
