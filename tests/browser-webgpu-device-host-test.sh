#!/bin/sh
# Checks WebGPU's device layer (libbrowser/webgpu: objects, devices, errors,
# the session, buffers, textures, views, samplers, query sets, layouts, the waits
# for the GPU, command encoders, the copies and submit, the command stream and the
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
includes="-I. -I$directory -Itests"
cflags="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"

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
$directory/webgpu/buffer.c
$directory/webgpu/client.c
$directory/webgpu/client-buffer.c
$directory/webgpu/dispatch.c
$directory/webgpu/stream.c
$directory/webgpu/format.c
$directory/webgpu/layout-object.c
$directory/webgpu/layout-shape.c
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
$directory/base/vector.c
$directory/base/hash.c
tests/browser-webgpu-null.c
"

# The checks, one a line.
checks="
tests/browser-webgpu-device-host-test.c
tests/browser-webgpu-device-cases.c
tests/browser-webgpu-buffer-cases.c
tests/browser-webgpu-client-cases.c
tests/browser-webgpu-texture-cases.c
tests/browser-webgpu-encoder-cases.c
tests/browser-webgpu-copy-cases.c
tests/browser-webgpu-layout-cases.c
"

objects=""
for source in $parts; do
	object="$work/$(basename "$source" .c).o"
	"$cc" $cflags $includes -include "$work/alloc-wrap.h" -c "$source" -o "$object" || {
		echo "$name: FAIL (build $source)"
		exit 1
	}
	objects="$objects $object"
done
for source in $checks; do
	object="$work/$(basename "$source" .c).o"
	"$cc" $cflags $includes -c "$source" -o "$object" || {
		echo "$name: FAIL (build $source)"
		exit 1
	}
	objects="$objects $object"
done
"$cc" $cflags $objects -o "$work/test" || {
	echo "$name: FAIL (link)"
	exit 1
}

ASAN_OPTIONS=detect_leaks=1 timeout 600 "$work/test"
status=$?
if [ "$status" -ne 0 ]; then
	echo "$name: FAIL (status $status)"
	exit 1
fi
exit 0
