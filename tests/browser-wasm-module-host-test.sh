#!/bin/sh
# Checks the WebAssembly module reader (libbrowser/wasm/module.c and
# reader.c) linked alone, under ASan and UBSan: each rule of the format with
# an example that keeps it and one that breaks it, damaged and cut modules,
# the failure of each allocation, and two small C programs built for wasm32
# (when clang and wasm-ld can build them).
# Last line: browser-wasm-module-host-test: PASS or FAIL.
#   sh tests/browser-wasm-module-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-wasm-module-host-test}
name=browser-wasm-module-host-test
mkdir -p "$work" "$work/modules" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-clang}
directory=userland/desktop/libbrowser
includes="-I. -I$directory"
cflags="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"

# The reader is compiled with the test's allocator, so that each allocation can be made to fail.
cat >"$work/alloc-wrap.h" <<'WRAP'
#include <stddef.h>
#include <stdlib.h>
void *wasm_test_malloc(size_t size);
void *wasm_test_calloc(size_t count, size_t size);
void *wasm_test_realloc(void *pointer, size_t size);
#define malloc(sz) wasm_test_malloc(sz)
#define calloc(n, sz) wasm_test_calloc((n), (sz))
#define realloc(p, sz) wasm_test_realloc((p), (sz))
WRAP
"$cc" $cflags $includes -include "$work/alloc-wrap.h" -c "$directory/wasm/module.c" -o "$work/module.o" &&
"$cc" $cflags $includes -include "$work/alloc-wrap.h" -c "$directory/wasm/reader.c" -o "$work/reader.o" &&
"$cc" $cflags $includes -c tests/browser-wasm-module-host-test.c -o "$work/test.o" &&
"$cc" $cflags "$work/test.o" "$work/module.o" "$work/reader.o" -o "$work/test" || {
	echo "$name: FAIL (build)"
	exit 1
}

# Two small C programs for wasm32, made here and not kept in the tree.
cat >"$work/sum.c" <<'PROGRAM'
int numbers[64];
static int twice(int value) { return value * 2; }
int sum(int count) { int total = 0; for (int i = 0; i < count; i++) total += twice(numbers[i & 63]); return total; }
PROGRAM
cat >"$work/table.c" <<'PROGRAM'
typedef int (*operation)(int, int);
static int add(int a, int b) { return a + b; }
static int subtract(int a, int b) { return a - b; }
static const char greeting[] = "a data segment";
operation operations[2] = {add, subtract};
int apply(int which, int a, int b) { return operations[which & 1](a, b) + greeting[which & 7]; }
double half(float value) { return value / 2.0; }
long long wide(long long value) { return value * 1234567890123LL; }
PROGRAM
directory_argument=
for program in sum table; do
	if "$cc" --target=wasm32 -nostdlib -O1 -Wl,--no-entry -Wl,--export-all -o "$work/modules/$program.wasm" "$work/$program.c" 2>"$work/$program.log"; then
		directory_argument=$work/modules
	else
		echo "SKIP $program.wasm (no wasm32 compiler or linker, see $work/$program.log)"
	fi
done

if [ -n "$directory_argument" ]; then
	WASM_MODULES=${WASM_MODULES:-$directory_argument} ASAN_OPTIONS=detect_leaks=1 timeout 600 "$work/test"
else
	ASAN_OPTIONS=detect_leaks=1 timeout 600 "$work/test"
fi
exit $?
