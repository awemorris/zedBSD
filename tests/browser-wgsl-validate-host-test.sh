#!/bin/sh
# Checks the validation of WGSL modules (libbrowser/wgsl/validate.c, flow.c,
# attribute.c, attribute-io.c, entry.c, uses.c, shader-stage.c, memory.c, handles.c, uniform*.c) linked with the reader
# and the check, under ASan and UBSan: the behaviour analysis and where break,
# continue and return may stand, the entry points, the attributes and diagnostic
# controls, what each stage may use, what an entry point uses and its bindings,
# the roots of memory, the alias analysis and the textures used with samplers,
# the uniformity analysis,
# large sources on a 1 MiB stack, the failure of each allocation and sources
# whose tokens are moved about.
# --fuzz SECONDS runs libFuzzer for that long instead.
# Last line: browser-wgsl-validate-host-test: PASS or FAIL.
#   sh tests/browser-wgsl-validate-host-test.sh [--fuzz SECONDS] [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
fuzz=
if [ "${1:-}" = --fuzz ]; then
	fuzz=$2
	shift 2
fi
work=${1:-$root/build/tmp/browser-wgsl-validate-host-test}
name=browser-wgsl-validate-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-clang}
directory=userland/desktop/libbrowser
includes="-I. -I$directory -Itests"
cflags="-std=c11 -D_DEFAULT_SOURCE -DVM_HEAP_NEW=1 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -pthread"

# The validation and the array it grows are compiled with the test's allocator, so that each allocation can be made to fail.
wrapped="wgsl/validate.c wgsl/flow.c wgsl/attribute.c wgsl/attribute-io.c wgsl/entry.c wgsl/uses.c wgsl/shader-stage.c wgsl/memory.c wgsl/handles.c wgsl/uniform.c wgsl/uniform-expression.c wgsl/uniform-statement.c wgsl/uniform-join.c base/vector.c"
plain="wgsl/lexer.c wgsl/number.c wgsl/template.c wgsl/tree.c wgsl/parse.c wgsl/parse-expression.c wgsl/parse-statement.c wgsl/names.c wgsl/symbols.c wgsl/predeclared.c wgsl/type.c wgsl/layout.c wgsl/declare.c wgsl/type-name.c wgsl/constant.c wgsl/expression.c wgsl/operator.c wgsl/call.c wgsl/construct.c wgsl/access.c wgsl/statement.c wgsl/value.c wgsl/scalar.c wgsl/half.c wgsl/builtin.c wgsl/builtin-texture.c wgsl/evaluate.c wgsl/evaluate-math.c wgsl/evaluate-pack.c base/buffer.c base/utf.c vm/number.c js/unicode-props-table.c"

# The cases of each group of rules.
cases="tests/browser-wgsl-validate-flow-cases.c tests/browser-wgsl-validate-attribute-cases.c tests/browser-wgsl-validate-uses-cases.c tests/browser-wgsl-validate-entry-cases.c tests/browser-wgsl-validate-alias-cases.c tests/browser-wgsl-validate-uniform-cases.c tests/browser-wgsl-validate-uniform-flow-cases.c tests/browser-wgsl-validate-uniform-run.c"

# The libFuzzer run: everything compiled for coverage, from a few modules and a dictionary.
if [ -n "$fuzz" ]; then
	sources=
	for source in $wrapped $plain; do
		sources="$sources $directory/$source"
	done
	mkdir -p "$work/corpus" || { echo "$name: FAIL (mkdir)"; exit 1; }
	printf 'var<private> c: bool; var<private> x: i32; fn f() { loop { if c { break; } continue; continuing { x++; break if c; } } }' >"$work/corpus/a"
	printf 'fn f(a: i32) -> i32 { for (var i = 0; i < 4; i++) { switch a { case 1, 2: { continue; } default: { break; } } } return a; }' >"$work/corpus/b"
	printf 'var<private> c: bool; @fragment fn f() { while c { if c { discard; } else if !c { return; } else { break; } } }' >"$work/corpus/c"
	printf 'diagnostic(off, derivative_uniformity); @diagnostic(warning, foo.bar) fn f() {} @compute @workgroup_size(8, 4) fn g() {}' >"$work/corpus/d"
	printf 'var<private> c: bool; var<private> x: i32; fn g() { loop { let s = 1; if c { break; } continuing { x += s; loop { if c { continue; } break; } } } }' >"$work/corpus/e"
	printf '@group(0) @binding(0) var<uniform> u: vec4f; @id(3) override o: i32; struct S { @location(0) @interpolate(flat, either) a: u32 } @vertex fn v(@builtin(vertex_index) i: u32) -> @builtin(position) @invariant vec4f { return u; }' >"$work/corpus/f"
	printf 'var<private> g: bool; var<workgroup> w: i32; fn a(p: ptr<function, bool>) -> bool { *p = g; return *p && dpdx(1.0) > 0.0; } @compute @workgroup_size(1) fn e() { var v: bool; _ = g && a(&v); _ = workgroupUniformLoad(&w); }' >"$work/corpus/g"
	printf 'var<private> g: bool; fn f(p: ptr<function, i32>) { *p += 1; } @fragment fn e() { var x = 0; for (var i = 0; i < 4; i++) { if g { continue; } else if x > 1 { break; } switch x { case 1: { f(&x); break; } default: { return; } } } loop { var y = x; continuing { @diagnostic(warning, derivative_uniformity) { _ = dpdx(1.0); } break if y > 0; } } while g { x++; } }' >"$work/corpus/h"
	: >"$work/dict"
	for word in 'loop {' 'continuing {' 'break;' 'continue;' 'return;' 'discard;' 'break if c;' 'if c {' 'else {' 'switch 1 {' 'case 1:' default 'for (;;) {' 'while c {' \
		'let s = 1;' 'x += s;' 'var<private> c: bool;' '@vertex' '@fragment' '@compute' '@workgroup_size(1)' '@diagnostic(off, a)' 'diagnostic(info, derivative_uniformity);' \
		'@group(0)' '@binding(0)' '@id(1)' '@location(0)' '@builtin(position)' '@interpolate(flat, first)' '@invariant' '@must_use' '-1' '4u' \
		'workgroupBarrier();' 'dpdx(1.0)' 'workgroupUniformLoad(&w)' '&&' '||' 'ptr<function, bool>' '*p = g;' 'x++;' 'diagnostic(warning, derivative_uniformity);' \
		'if g {' 'else if g {' 'switch x {' 'default: {' 'for (var i = 0; i < 4; i++) {' 'while g {' '@diagnostic(off, derivative_uniformity)' 'break if g;' '-> i32' 'fn f() {' '{' '}' '(' ')' ';' ':' ',' '.' '='; do
		printf '"%s"\n' "$word" >>"$work/dict"
	done
	if "$cc" $cflags $includes -fsanitize=fuzzer,address,undefined tests/browser-wgsl-validate-fuzz.c tests/browser-wgsl-validate-uniform-run.c $sources -lm -o "$work/fuzz" 2>"$work/fuzz-build.log"; then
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
for source in tests/browser-wgsl-validate-host-test.c tests/browser-wgsl-validate-fuzz.c $cases; do
	object=$work/$(basename "${source%.c}").o
	"$cc" $cflags $includes -c "$source" -o "$object" || { echo "$name: FAIL (build)"; exit 1; }
	objects="$objects $object"
done
"$cc" $cflags $objects -lm -o "$work/test" || {
	echo "$name: FAIL (build)"
	exit 1
}

ASAN_OPTIONS=detect_leaks=1 timeout 900 "$work/test" "$times"
status=$?
if [ $status -ne 0 ]; then
	echo "$name: FAIL"
fi
exit $status
