#!/bin/sh
# Checks WebGPU's device layer (libbrowser/webgpu: objects, devices, errors,
# the session, buffers, layouts, the waits for the GPU, the command stream and the
# page's side of it) on a backend without a GPU, under ASan and UBSan, with each
# allocation made to fail in turn.
# Last line: browser-webgpu-device-host-test: PASS or FAIL.
#   sh tests/browser-webgpu-device-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-webgpu-device-host-test}
name=browser-webgpu-device-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-clang}
directory=userland/desktop/libbrowser
includes="-I. -I$directory -Itests -Iapps/keiland/include"
cflags="-std=c11 -D_DEFAULT_SOURCE -DVM_HEAP_NEW=1 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -pthread"

# The parts under test are compiled with the test's allocator, so that each allocation can be made to fail.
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

# The parts under test, one a line.
parts="
$directory/webgpu/binder.c
$directory/webgpu/buffer.c
$directory/webgpu/client.c
$directory/webgpu/client-buffer.c
$directory/webgpu/compute-pass.c
$directory/webgpu/render-attachment.c
$directory/webgpu/render-pass.c
$directory/webgpu/draw.c
$directory/webgpu/bundle.c
$directory/webgpu/compute-pipeline.c
$directory/webgpu/render-pipeline.c
$directory/webgpu/layout-default.c
$directory/webgpu/stage.c
$directory/webgpu/set-form.c
$directory/webgpu/dispatch.c
$directory/webgpu/stream.c
$directory/webgpu/format.c
$directory/webgpu/layout-object.c
$directory/webgpu/layout-shape.c
$directory/webgpu/module.c
$directory/webgpu/module-needs.c
$directory/webgpu/group.c
$directory/webgpu/group-uses.c
$directory/webgpu/object.c
$directory/webgpu/device.c
$directory/webgpu/error.c
$directory/webgpu/session.c
$directory/webgpu/limits.c
$directory/webgpu/usage.c
$directory/webgpu/wait.c
$directory/webgpu/texture.c
$directory/webgpu/texture-object.c
$directory/webgpu/sampler.c
$directory/webgpu/encoder.c
$directory/webgpu/copy-buffer.c
$directory/webgpu/copy-query.c
$directory/webgpu/copy-texture.c
$directory/webgpu/write-texture.c
$directory/webgpu/submit.c
$directory/webgpu/target.c
$directory/webgpu/vertex.c
$directory/base/vector.c
$directory/base/hash.c
$directory/wgsl/lexer.c
$directory/wgsl/number.c
$directory/wgsl/template.c
$directory/wgsl/tree.c
$directory/wgsl/parse.c
$directory/wgsl/parse-expression.c
$directory/wgsl/parse-statement.c
$directory/wgsl/names.c
$directory/wgsl/symbols.c
$directory/wgsl/predeclared.c
$directory/wgsl/type.c
$directory/wgsl/layout.c
$directory/wgsl/declare.c
$directory/wgsl/type-name.c
$directory/wgsl/constant.c
$directory/wgsl/expression.c
$directory/wgsl/operator.c
$directory/wgsl/call.c
$directory/wgsl/construct.c
$directory/wgsl/access.c
$directory/wgsl/statement.c
$directory/wgsl/value.c
$directory/wgsl/scalar.c
$directory/wgsl/half.c
$directory/wgsl/builtin.c
$directory/wgsl/builtin-texture.c
$directory/wgsl/evaluate.c
$directory/wgsl/evaluate-math.c
$directory/wgsl/evaluate-pack.c
$directory/wgsl/validate.c
$directory/wgsl/flow.c
$directory/wgsl/attribute.c
$directory/wgsl/attribute-io.c
$directory/wgsl/entry.c
$directory/wgsl/uses.c
$directory/wgsl/shader-stage.c
$directory/wgsl/memory.c
$directory/wgsl/handles.c
$directory/wgsl/uniform.c
$directory/wgsl/uniform-expression.c
$directory/wgsl/uniform-statement.c
$directory/wgsl/uniform-join.c
$directory/wgsl/emit.c
$directory/wgsl/emit-type.c
$directory/wgsl/emit-stage.c
$directory/wgsl/emit-expression.c
$directory/wgsl/emit-operator.c
$directory/wgsl/override.c
$directory/wgsl/emit-builtin.c
$directory/wgsl/emit-pack.c
$directory/wgsl/emit-convert.c
$directory/wgsl/emit-effect.c
$directory/wgsl/emit-statement.c
$directory/wgsl/emit-call.c
$directory/wgsl/emit-flow.c
$directory/wgsl/emit-path.c
$directory/wgsl/emit-memory.c
$directory/wgsl/emit-resource.c
$directory/wgsl/emit-sync.c
$directory/wgsl/emit-sample.c
$directory/wgsl/emit-texel.c
$directory/wgsl/emit-binding.c
userland/desktop/libglesv2/glsl/module.c
userland/desktop/libglesv2/glsl/arena.c
$directory/base/buffer.c
$directory/base/utf.c
$directory/base/job.c
$directory/base/thread.c
$directory/base/once.c
$directory/vm/number.c
$directory/js/unicode-props-table.c
tests/browser-webgpu-null.c
"

# The checks, one a line.
checks="
tests/browser-webgpu-device-host-test.c
tests/browser-webgpu-device-cases.c
tests/browser-webgpu-buffer-cases.c
tests/browser-webgpu-client-cases.c
tests/browser-webgpu-layout-cases.c
tests/browser-webgpu-texture-cases.c
tests/browser-webgpu-encoder-cases.c
tests/browser-webgpu-module-cases.c
tests/browser-webgpu-pipeline-cases.c
tests/browser-webgpu-compute-cases.c
tests/browser-webgpu-vertex-cases.c
tests/browser-webgpu-render-cases.c
tests/browser-webgpu-render-pass-cases.c
tests/browser-webgpu-draw-cases.c
userland/tests/browser-threads/threads-posix.c
tests/browser-webgpu-copy-cases.c
tests/browser-webgpu-group-cases.c
"

objects=""
for source in $parts; do
	object="$work/$(echo "${source%.c}" | tr / -).o"
	"$cc" $cflags $includes -include "$work/alloc-wrap.h" -c "$source" -o "$object" || {
		echo "$name: FAIL (build $source)"
		exit 1
	}
	objects="$objects $object"
done
for source in $checks; do
	object="$work/$(echo "${source%.c}" | tr / -).o"
	"$cc" $cflags $includes -c "$source" -o "$object" || {
		echo "$name: FAIL (build $source)"
		exit 1
	}
	objects="$objects $object"
done
"$cc" $cflags $objects -lm -lpthread -o "$work/test" || {
	echo "$name: FAIL (link)"
	exit 1
}

ASAN_OPTIONS=detect_leaks=1 timeout 600 "$work/test"
status=$?
if [ "$status" -ne 0 ]; then
	echo "$name: FAIL (status $status)"
	exit 1
fi

# The parts that use threads again under the thread sanitizer, which finds races between the parse threads and the device's.
thread_flags="-std=c11 -D_DEFAULT_SOURCE -DVM_HEAP_NEW=1 -O1 -g -Wall -Wextra -Werror -fsanitize=thread -fno-omit-frame-pointer -pthread"
objects=""
for source in $parts $checks; do
	object="$work/tsan-$(echo "${source%.c}" | tr / -).o"
	"$cc" $thread_flags $includes -c "$source" -o "$object" 2>"$work/tsan-build.log" || {
		cat "$work/tsan-build.log"
		echo "$name: FAIL (build $source with the thread sanitizer)"
		exit 1
	}
	objects="$objects $object"
done
"$cc" $thread_flags $objects -lm -lpthread -o "$work/test-tsan" || {
	echo "$name: FAIL (link with the thread sanitizer)"
	exit 1
}
TSAN_OPTIONS=halt_on_error=1 timeout 600 "$work/test-tsan" threads
status=$?
if [ "$status" -ne 0 ]; then
	echo "$name: FAIL (thread sanitizer, status $status)"
	exit 1
fi
echo "$name: PASS"
exit 0
