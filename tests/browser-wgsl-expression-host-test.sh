#!/bin/sh
# Checks the types and values of WGSL expressions (libbrowser/wgsl/
# expression.c, operator.c, access.c, statement.c, value.c, scalar.c and the
# declarations that take values) linked with the parser, the names and the type
# table, under ASan and UBSan: literals, names, every operator over every pair
# of types, constant errors, short circuiting, the parts of values and of
# memory, the statements, every built-in function (builtin.c,
# builtin-texture.c) and common shaders, sources of the largest size on a
# 1 MiB stack, the failure of each allocation and mutated sources.
# --fuzz SECONDS runs libFuzzer for that long instead.
# Last line: browser-wgsl-expression-host-test: PASS or FAIL.
#   sh tests/browser-wgsl-expression-host-test.sh [--fuzz SECONDS] [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
fuzz=
if [ "${1:-}" = --fuzz ]; then
	fuzz=$2
	shift 2
fi
work=${1:-$root/build/tmp/browser-wgsl-expression-host-test}
name=browser-wgsl-expression-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

# Every expression has a stage that says when its value is known: none is left for values not worked out.
if grep -rn 'STAGE_[U]NKNOWN' userland/desktop/libbrowser tests; then
	echo "$name: FAIL (a stage for values not worked out is left)"
	exit 1
fi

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
	printf 'const n = (3 + 1) * 2; alias A = array<vec3f, n / 2>; const b = 1 < 2 && 3.0 == 3; const_assert b;' >"$work/corpus/a"
	printf 'override o = 1; override p = o * 3 - 1; var<workgroup> w: array<i32, p>; const c = false && (1 / 1 == 1);' >"$work/corpus/b"
	printf 'const u = ~0u >> 28; const i = -2147483647i - 1i; const f = 0.1f + 0.2f; const x = 1 << 2u;' >"$work/corpus/c"
	printf 'fn f(a: i32, b: vec3f, m: mat2x3f) { _ = a / 2 + 1; _ = b * 2 - b; _ = a << 3u; _ = !(a > 0) || a == 1; }' >"$work/corpus/d"
	printf 'var<private> v: i32; fn g() { const k = 4; let l: i32 = v; _ = l %% k + v; const_assert k %% 3 == 1; }' >"$work/corpus/e"
	printf 'struct S { a: vec3f, b: array<i32, 4> } var<storage, read_write> s: S; fn f(p: ptr<function, i32>) -> i32 { let q = &s.b; var x = 1; x += 2; x++; s.a.x = 1.0; (*q)[x] = *p; switch x { case 1, 2: {} default: {} } if x > 0 { return 1; } return s.b[0]; }' >"$work/corpus/f"
	printf 'struct S { a: vec3f, b: array<i32, 2> } const t = array(vec2f(0, 1), vec2(2.5, 3)); const s = S(vec3(1), array(1, 2)); const u = bitcast<u32>(1.0f) + u32(2i); @must_use fn g(x: f32) -> i32 { return i32(x); } fn f(x: f32) { let y = g(x); _ = array(y, 1)[0] + bitcast<vec2<i32>>(vec2(x, 1.0)).x; _ = mat2x2f(mat2x2(1, 2, 3, 4)); _ = vec4(1, vec2(x), 2); }' >"$work/corpus/g"
	printf '@group(0) @binding(0) var t: texture_2d<f32>; @group(0) @binding(1) var s: sampler; var<workgroup> a: atomic<u32>; const r = frexp(1.5); fn f(x: f32, v: vec3f) { var q = modf(v); _ = array(r, frexp(x))[0].fract + q.whole.x + dot(v, cross(v, v)) * mix(x, 1.0, 0.5) + ldexp(x, 2); _ = textureSample(t, s, v.xy, vec2i(1, 2)) + textureGather(1, t, s, v.xy); atomicStore(&a, 1); _ = atomicCompareExchangeWeak(&a, 1, 2).old_value; _ = select(vec2(1, 2), vec2(3, 4), x > 0.0); }' >"$work/corpus/h"
	: >"$work/dict"
	for word in if else while for loop continuing break switch case default return fn struct storage read_write function ptr '.' '[' ']' '++' '--' '+=' xyz rgba p q x s m \
		alias const override var let const_assert i32 u32 f32 bool true false vec2f vec3f mat2x3f array \
		vec2 vec3 vec4 mat2x2 bitcast '@must_use' abs S g \
		max min clamp mix select dot cross frexp modf ldexp fract exp whole old_value determinant transpose \
		textureSample textureGather textureLoad textureStore textureDimensions texture_2d sampler \
		texture_storage_2d rgba8unorm write atomic workgroup atomicAdd atomicStore atomicCompareExchangeWeak \
		workgroupBarrier arrayLength dpdx pack4x8unorm extractBits \
		'@align' '@size' 0 1 2 31 32 4294967295u 2147483647i 9223372036854775807 1.5 2.0f 1e38f n o v a b \
		'+' '-' '*' '/' '%' '==' '!=' '<=' '>=' '&' '|' '^' '<<' '>>' '&&' '||' '!' '~' '<' '>' '(' ')' \
		'{' '}' ';' ':' ',' '='; do
		printf '"%s"\n' "$word" >>"$work/dict"
	done
	if "$cc" $cflags $includes -fsanitize=fuzzer,address,undefined tests/browser-wgsl-expression-fuzz.c $sources -lm -o "$work/fuzz" 2>"$work/fuzz-build.log"; then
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
"$cc" $cflags $includes -c tests/browser-wgsl-expression-fuzz.c -o "$work/fuzz-plain.o" &&
"$cc" $cflags $includes -c tests/browser-wgsl-expression-host-test.c -o "$work/test.o" &&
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
