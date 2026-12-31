#!/bin/sh
# Checks the constant values of WGSL and the arithmetic of their scalars
# (libbrowser/wgsl/value.c, scalar.c and half.c) with the type table, under
# ASan and UBSan: widths, values made and their parts, the automatic and the
# explicit conversions, every operator, f32 against the C float, every
# binary16 pattern, the failure of each allocation and random operations.
# --fuzz SECONDS runs libFuzzer for that long instead.
# Last line: browser-wgsl-value-host-test: PASS or FAIL.
#   sh tests/browser-wgsl-value-host-test.sh [--fuzz SECONDS] [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
fuzz=
if [ "${1:-}" = --fuzz ]; then
	fuzz=$2
	shift 2
fi
work=${1:-$root/build/tmp/browser-wgsl-value-host-test}
name=browser-wgsl-value-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-clang}
directory=userland/desktop/libbrowser
includes="-I. -I$directory"
cflags="-std=c11 -D_DEFAULT_SOURCE -DVM_HEAP_NEW=1 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -pthread"
# The values, the types they are of and the array they grow run with the test's allocator.
wrapped="wgsl/value.c wgsl/scalar.c wgsl/half.c wgsl/type.c wgsl/layout.c base/vector.c"

# The libFuzzer run: everything compiled for coverage.
if [ -n "$fuzz" ]; then
	sources=
	for source in $wrapped; do
		sources="$sources $directory/$source"
	done
	mkdir -p "$work/corpus" || { echo "$name: FAIL (mkdir)"; exit 1; }
	if "$cc" $cflags $includes -fsanitize=fuzzer,address,undefined tests/browser-wgsl-value-fuzz.c $sources -lm -o "$work/fuzz" 2>"$work/fuzz-build.log"; then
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

# The allocator the wrapped sources are compiled against, so that each allocation can be made to fail.
cat >"$work/alloc-wrap.h" <<'WRAP'
#include <stddef.h>
#include <stdlib.h>
void *wgsl_test_malloc(size_t size);
void *wgsl_test_calloc(size_t count, size_t size);
void *wgsl_test_realloc(void *pointer, size_t size);
#define malloc(sz) wgsl_test_malloc(sz)
#define calloc(n, sz) wgsl_test_calloc((n), (sz))
#define realloc(p, sz) wgsl_test_realloc((p), (sz))
WRAP
objects=
for source in $wrapped; do
	object=$work/$(echo "${source%.c}" | tr / -).o
	"$cc" $cflags $includes -include "$work/alloc-wrap.h" -c "$directory/$source" -o "$object" || { echo "$name: FAIL (build)"; exit 1; }
	objects="$objects $object"
done
"$cc" $cflags $includes -c tests/browser-wgsl-value-fuzz.c -o "$work/fuzz-plain.o" &&
"$cc" $cflags $includes -c tests/browser-wgsl-value-host-test.c -o "$work/test.o" &&
"$cc" $cflags "$work/test.o" "$work/fuzz-plain.o" $objects -lm -o "$work/test" || {
	echo "$name: FAIL (build)"
	exit 1
}

ASAN_OPTIONS=detect_leaks=1 timeout 900 "$work/test" "$times"
status=$?
if [ $status -ne 0 ]; then
	echo "$name: FAIL"
fi
exit $status
