#!/bin/sh
# Checks the types of WGSL declarations (libbrowser/wgsl/declare.c,
# type-name.c, constant.c, expression.c and operator.c) linked with the parser,
# the names and the type table, under ASan and UBSan: the types written for
# each declaration, the places and texts of errors, every built-in type name, module variables of
# every space, sources of the largest size on a 1 MiB stack, the failure of
# each allocation and mutated sources.
# --fuzz SECONDS runs libFuzzer for that long instead.
# Last line: browser-wgsl-declare-host-test: PASS or FAIL.
#   sh tests/browser-wgsl-declare-host-test.sh [--fuzz SECONDS] [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
fuzz=
if [ "${1:-}" = --fuzz ]; then
	fuzz=$2
	shift 2
fi
work=${1:-$root/build/tmp/browser-wgsl-declare-host-test}
name=browser-wgsl-declare-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-clang}
directory=userland/desktop/libbrowser
includes="-I. -I$directory"
cflags="-std=c11 -D_DEFAULT_SOURCE -DVM_HEAP_NEW=1 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -pthread"
wrapped="wgsl/names.c wgsl/symbols.c wgsl/predeclared.c wgsl/type.c wgsl/layout.c wgsl/declare.c wgsl/type-name.c wgsl/constant.c wgsl/expression.c wgsl/operator.c wgsl/call.c wgsl/construct.c wgsl/access.c wgsl/statement.c wgsl/value.c wgsl/scalar.c wgsl/half.c wgsl/builtin.c wgsl/builtin-texture.c wgsl/evaluate.c wgsl/evaluate-math.c wgsl/evaluate-pack.c base/vector.c"
plain="wgsl/lexer.c wgsl/number.c wgsl/template.c wgsl/tree.c wgsl/parse.c wgsl/parse-expression.c wgsl/parse-statement.c base/buffer.c base/utf.c vm/number.c js/unicode-props-table.c"

# The libFuzzer run: everything compiled for coverage, from a few modules and a dictionary.
if [ -n "$fuzz" ]; then
	sources=
	for source in $wrapped $plain; do
		sources="$sources $directory/$source"
	done
	mkdir -p "$work/corpus" || { echo "$name: FAIL (mkdir)"; exit 1; }
	printf 'const n = 4; alias A = array<vec3f, n>; struct S { @align(16) a: f32, @size(64) b: A }' >"$work/corpus/a"
	printf 'var<storage, read_write> v: array<atomic<u32>>; var<uniform> u: vec4<f32>; var t: texture_storage_2d<rgba8unorm, write>;' >"$work/corpus/b"
	printf 'override o: u32 = 3; var<workgroup> w: array<i32, o>; var<workgroup> x: array<i32, (o)>; var s: sampler;' >"$work/corpus/c"
	printf 'struct S { a: i32 } fn f(p: ptr<function, S>, t: texture_2d<f32>) -> vec2u { var v: S; let q: u32 = 8; return vec2u(); }' >"$work/corpus/d"
	printf 'const m: i32 = 3; alias B = mat2x3<f32>; var<private> p: array<B, m>; var<private> q = 1;' >"$work/corpus/e"
	: >"$work/dict"
	for word in alias const fn override struct var let i32 u32 f32 bool vec2f vec3 vec4 mat2x3 array atomic ptr \
		sampler texture_2d texture_storage_2d texture_depth_cube function private workgroup uniform storage read \
		write read_write rgba8unorm '@align' '@size' 0 1 4 2147483647 4294967295u S A B n o v '<' '>' '(' ')' \
		'{' '}' ';' ':' ',' '='; do
		printf '"%s"\n' "$word" >>"$work/dict"
	done
	if "$cc" $cflags $includes -fsanitize=fuzzer,address,undefined tests/browser-wgsl-declare-fuzz.c $sources -lm -o "$work/fuzz" 2>"$work/fuzz-build.log"; then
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

# The checking, the names, the type table and the array they grow are compiled with the test's allocator, so that each allocation can be made to fail.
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
"$cc" $cflags $includes -c tests/browser-wgsl-declare-fuzz.c -o "$work/fuzz-plain.o" &&
"$cc" $cflags $includes -c tests/browser-wgsl-declare-host-test.c -o "$work/test.o" &&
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
