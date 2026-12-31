#!/bin/sh
# Checks the WGSL tokens (libbrowser/wgsl/) linked alone, under ASan and
# UBSan: each rule of the lexical structure with a source that keeps it and
# one that breaks it, the template lists, damaged and cut sources, sources of
# the largest size, the failure of each allocation, and the places of errors.
# Last line: browser-wgsl-token-host-test: PASS or FAIL.
#   sh tests/browser-wgsl-token-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-wgsl-token-host-test}
name=browser-wgsl-token-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-clang}
directory=userland/desktop/libbrowser
includes="-I. -I$directory"
cflags="-std=c11 -D_DEFAULT_SOURCE -DVM_HEAP_NEW=1 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"

# The reader and the array it grows are compiled with the test's allocator, so that each allocation can be made to fail.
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
for source in wgsl/lexer.c wgsl/number.c wgsl/template.c base/vector.c; do
	object=$work/$(basename "$source" .c).o
	"$cc" $cflags $includes -include "$work/alloc-wrap.h" -c "$directory/$source" -o "$object" || { echo "$name: FAIL (build)"; exit 1; }
	objects="$objects $object"
done
for source in base/buffer.c base/utf.c vm/number.c js/unicode-props-table.c; do
	object=$work/$(basename "$source" .c)-plain.o
	"$cc" $cflags $includes -c "$directory/$source" -o "$object" || { echo "$name: FAIL (build)"; exit 1; }
	objects="$objects $object"
done
"$cc" $cflags $includes -c tests/browser-wgsl-token-host-test.c -o "$work/test.o" &&
"$cc" $cflags "$work/test.o" $objects -lm -o "$work/test" || {
	echo "$name: FAIL (build)"
	exit 1
}

ASAN_OPTIONS=detect_leaks=1 timeout 600 "$work/test"
status=$?
if [ $status -ne 0 ]; then
	echo "$name: FAIL"
fi
exit $status
