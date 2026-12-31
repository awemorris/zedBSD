#!/bin/sh
# Checks the record of WebGPU's buffer and texture uses
# (libbrowser/webgpu/usage.c) linked alone with the growable array and the
# hash, under ASan and UBSan.
# Last line: browser-webgpu-usage-host-test: PASS or FAIL.
#   sh tests/browser-webgpu-usage-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-webgpu-usage-host-test}
name=browser-webgpu-usage-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-clang}
directory=userland/desktop/libbrowser
includes="-I. -I$directory"
cflags="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"

# The record and the array are compiled with the test's allocator, so that each allocation can be counted and made to fail.
cat >"$work/alloc-wrap.h" <<'WRAP'
#include <stddef.h>
#include <stdlib.h>
void *webgpu_test_malloc(size_t size);
void *webgpu_test_calloc(size_t count, size_t size);
void *webgpu_test_realloc(void *pointer, size_t size);
#define malloc(sz) webgpu_test_malloc(sz)
#define calloc(n, sz) webgpu_test_calloc((n), (sz))
#define realloc(p, sz) webgpu_test_realloc((p), (sz))
WRAP
"$cc" $cflags $includes -include "$work/alloc-wrap.h" -c "$directory/webgpu/usage.c" -o "$work/usage.o" &&
"$cc" $cflags $includes -include "$work/alloc-wrap.h" -c "$directory/base/vector.c" -o "$work/vector.o" &&
"$cc" $cflags $includes -c "$directory/base/hash.c" -o "$work/hash.o" &&
"$cc" $cflags $includes -c tests/browser-webgpu-usage-host-test.c -o "$work/test.o" &&
"$cc" $cflags "$work/test.o" "$work/usage.o" "$work/vector.o" "$work/hash.o" -o "$work/test" || {
	echo "$name: FAIL (build)"
	exit 1
}

ASAN_OPTIONS=detect_leaks=1 timeout 600 "$work/test"
status=$?
if [ "$status" -ne 0 ]; then
	echo "$name: FAIL (status $status)"
	exit 1
fi
exit 0
