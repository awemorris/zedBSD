#!/bin/sh
# Checks the WGSL type table (libbrowser/wgsl/type.c and layout.c) under ASan
# and UBSan: every rule of the types, the table of alignment and size, the
# structure layouts of the language's examples, the limits, the uniform address
# space, properties and places, random types compared with a slow calculation,
# and the failure of each allocation.
# Last line: browser-wgsl-type-host-test: PASS or FAIL.
#   sh tests/browser-wgsl-type-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-wgsl-type-host-test}
name=browser-wgsl-type-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-clang}
directory=userland/desktop/libbrowser
includes="-I. -I$directory"
cflags="-std=c11 -D_DEFAULT_SOURCE -DVM_HEAP_NEW=1 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -pthread"
# The table and the array it grows run with the test's allocator; the reader and the names are linked as they are.
wrapped="wgsl/type.c wgsl/layout.c base/vector.c"
plain="wgsl/lexer.c wgsl/number.c wgsl/template.c wgsl/tree.c wgsl/parse.c wgsl/parse-expression.c wgsl/parse-statement.c wgsl/predeclared.c wgsl/symbols.c wgsl/names.c base/buffer.c base/utf.c vm/number.c js/unicode-props-table.c"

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
for source in $plain; do
	object=$work/$(echo "${source%.c}" | tr / -).o
	"$cc" $cflags $includes -c "$directory/$source" -o "$object" || { echo "$name: FAIL (build)"; exit 1; }
	objects="$objects $object"
done
"$cc" $cflags $includes -c tests/browser-wgsl-type-host-test.c -o "$work/test.o" &&
"$cc" $cflags "$work/test.o" $objects -lm -o "$work/test" || {
	echo "$name: FAIL (build)"
	exit 1
}

ASAN_OPTIONS=detect_leaks=1 timeout 900 "$work/test"
status=$?
if [ $status -ne 0 ]; then
	echo "$name: FAIL"
fi
exit $status
