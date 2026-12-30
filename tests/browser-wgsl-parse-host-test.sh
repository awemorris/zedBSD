#!/bin/sh
# Checks the WGSL parser (libbrowser/wgsl/) linked alone, under ASan and
# UBSan: each rule of the module, declarations, expressions, attributes,
# structures, functions and statements with a source that keeps it and one that
# breaks it, the table of template lists, every pair of binary operators, the
# bounds, whole shaders, damaged and mutated sources, sources of the largest
# size on a 1 MiB stack, and the failure of each allocation.
# --fuzz SECONDS runs libFuzzer for that long instead.
# Last line: browser-wgsl-parse-host-test: PASS or FAIL.
#   sh tests/browser-wgsl-parse-host-test.sh [--fuzz SECONDS] [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
fuzz=
if [ "${1:-}" = --fuzz ]; then
	fuzz=$2
	shift 2
fi
work=${1:-$root/build/tmp/browser-wgsl-parse-host-test}
name=browser-wgsl-parse-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-clang}
directory=userland/desktop/libbrowser
includes="-I. -I$directory"
cflags="-std=c11 -D_DEFAULT_SOURCE -DVM_HEAP_NEW=1 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -pthread"
wrapped="wgsl/lexer.c wgsl/number.c wgsl/template.c wgsl/tree.c wgsl/parse.c wgsl/parse-expression.c wgsl/parse-statement.c base/vector.c"
plain="base/buffer.c base/utf.c vm/number.c js/unicode-props-table.c"

# The libFuzzer run: the reader compiled for coverage, from the examples of the table and a dictionary.
if [ -n "$fuzz" ]; then
	sources=
	for source in $wrapped $plain; do
		sources="$sources $directory/$source"
	done
	mkdir -p "$work/corpus" || { echo "$name: FAIL (mkdir)"; exit 1; }
	printf 'const v = (x)<=0;' >"$work/corpus/a"
	printf 'const v = array<f32,(x)<=0>(1);' >"$work/corpus/b"
	printf 'const v = f(i<n,(x)<=0);' >"$work/corpus/c"
	printf 'const v = a[i]<b[j]&&c[k]>d;' >"$work/corpus/d"
	printf 'const x:array<i32,2>=array<i32,2>(1,2);' >"$work/corpus/e"
	printf 'enable f16; diagnostic(off, a.b); var<storage, read_write> s : array<f32>; const_assert a<b<<c>(d);' >"$work/corpus/f"
	printf 'struct S { @align(16) a : f32 } @group(0) @binding(0) var<uniform> u : S; @compute @workgroup_size(1) fn m() {}' >"$work/corpus/g"
	printf '@vertex fn v(@builtin(vertex_index) i : u32) -> @builtin(position) vec4f { if i<1u { return vec4f(); } else if i>2u { discard; } return vec4f(1.0); }' >"$work/corpus/h"
	printf 'fn s() { var i = 0; loop { switch i { case 0, 1: { i++; } default { break; } } continuing { i += 2; break if i > 9; } } }' >"$work/corpus/i"
	printf 'fn t() { for (var i = 0; i < 4; i++) { while i < 2 { *p.x = 1; _ = a[i]; f(a<b, (c)<=d); } } }' >"$work/corpus/j"
	: >"$work/dict"
	for word in alias break case const const_assert continue continuing default diagnostic discard else enable \
		false fn for if let loop override requires return struct switch true var while '&' '&&' '->' '@' '/' '!' \
		'[' ']' '{' '}' ':' ',' '=' '==' '!=' '<' '<=' '<<' '>' '>=' '>>' '%' '-' '--' '.' '+' '++' '|' '||' '(' ')' \
		';' '*' '~' '^' '+=' '-=' '*=' '/=' '%=' '&=' '|=' '^=' '<<=' '>>=' '_' align binding blend_src builtin compute \
		interpolate invariant location must_use size subgroup_size vertex fragment group id workgroup_size; do
		printf '"%s"\n' "$word" >>"$work/dict"
	done
	if "$cc" $cflags $includes -fsanitize=fuzzer,address,undefined tests/browser-wgsl-parse-fuzz.c $sources -lm -o "$work/fuzz" 2>"$work/fuzz-build.log"; then
		ASAN_OPTIONS=detect_leaks=1 timeout $((fuzz + 120)) "$work/fuzz" -max_total_time="$fuzz" -max_len=4096 -dict="$work/dict" \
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
	echo "libFuzzer does not link here; running the mutations ten times over"
	times=10
else
	times=1
fi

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
for source in $wrapped; do
	object=$work/$(basename "$source" .c).o
	"$cc" $cflags $includes -include "$work/alloc-wrap.h" -c "$directory/$source" -o "$object" || { echo "$name: FAIL (build)"; exit 1; }
	objects="$objects $object"
done
for source in $plain; do
	object=$work/$(basename "$source" .c)-plain.o
	"$cc" $cflags $includes -c "$directory/$source" -o "$object" || { echo "$name: FAIL (build)"; exit 1; }
	objects="$objects $object"
done
"$cc" $cflags $includes -c tests/browser-wgsl-parse-fuzz.c -o "$work/fuzz-plain.o" &&
"$cc" $cflags $includes -c tests/browser-wgsl-parse-host-test.c -o "$work/test.o" &&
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
