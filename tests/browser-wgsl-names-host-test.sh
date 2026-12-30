#!/bin/sh
# Checks the WGSL name resolution (libbrowser/wgsl/) linked alone with the
# parser, under ASan and UBSan: each rule of declarations and scopes with a
# source that keeps it and one that breaks it, the resolution of names and the
# order of declarations, the places and texts of errors, the table of
# predeclared names, sources of the largest size on a 1 MiB stack, the
# failure of each allocation and mutated sources.
# --fuzz SECONDS runs libFuzzer for that long instead.
# Last line: browser-wgsl-names-host-test: PASS or FAIL.
#   sh tests/browser-wgsl-names-host-test.sh [--fuzz SECONDS] [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
fuzz=
if [ "${1:-}" = --fuzz ]; then
	fuzz=$2
	shift 2
fi
work=${1:-$root/build/tmp/browser-wgsl-names-host-test}
name=browser-wgsl-names-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-clang}
directory=userland/desktop/libbrowser
includes="-I. -I$directory"
cflags="-std=c11 -D_DEFAULT_SOURCE -DVM_HEAP_NEW=1 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -pthread"
wrapped="wgsl/lexer.c wgsl/number.c wgsl/template.c wgsl/tree.c wgsl/parse.c wgsl/parse-expression.c wgsl/parse-statement.c wgsl/predeclared.c wgsl/symbols.c wgsl/names.c base/vector.c"
plain="base/buffer.c base/utf.c vm/number.c js/unicode-props-table.c"

# The libFuzzer run: the reader and the resolution compiled for coverage, from a few modules and a dictionary.
if [ -n "$fuzz" ]; then
	sources=
	for source in $wrapped $plain; do
		sources="$sources $directory/$source"
	done
	mkdir -p "$work/corpus" || { echo "$name: FAIL (mkdir)"; exit 1; }
	printf 'const a = b; const b = 1;' >"$work/corpus/a"
	printf 'struct foo { a: i32 } fn t(foo: foo) -> foo { return foo; }' >"$work/corpus/b"
	printf 'fn f() { loop { let a = 1; continuing { let a = a; _ = a; break if a > 1; } } }' >"$work/corpus/c"
	printf 'const i = 9; fn f() { for (var i = i; i < 4; i++) { _ = i; } _ = i; }' >"$work/corpus/d"
	printf 'fn f() { switch a { case 1, b: { let c = 1; } default { while c < 1 { } } } } const a = 1; const b = 2; const c = 3;' >"$work/corpus/e"
	printf '@id(k) override x = 1; const k = 2; @compute @workgroup_size(n) fn m() { let n = 1; _ = n; } const n = 4;' >"$work/corpus/f"
	printf 'requires pointer_composite_access; var<private> p: array<vec4<f32>, 2>; const_assert p.x > 0; alias q = vec2u;' >"$work/corpus/g"
	: >"$work/dict"
	for word in alias const const_assert continuing else fn for if let loop override requires struct switch var while \
		case default break return i32 f32 vec2u vec4f array private read write rgba8unorm select textureSample \
		f16 vec2h 1h enable subgroups a b c x y n i '{' '}' '(' ')' '<' '>' ';' ':' ',' '=' '.' '->' '+'; do
		printf '"%s"\n' "$word" >>"$work/dict"
	done
	if "$cc" $cflags $includes -fsanitize=fuzzer,address,undefined tests/browser-wgsl-names-fuzz.c $sources -lm -o "$work/fuzz" 2>"$work/fuzz-build.log"; then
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

# The reader, the resolution and the array they grow are compiled with the test's allocator, so that each allocation can be made to fail.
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
"$cc" $cflags $includes -c tests/browser-wgsl-names-fuzz.c -o "$work/fuzz-plain.o" &&
"$cc" $cflags $includes -c tests/browser-wgsl-names-host-test.c -o "$work/test.o" &&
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
