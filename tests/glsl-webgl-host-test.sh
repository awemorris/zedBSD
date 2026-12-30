#!/bin/sh
# Builds the GLSL compiler (userland/desktop/libglesv2/glsl) with
# AddressSanitizer and UndefinedBehaviorSanitizer for the Linux host and runs
# tests/glsl-webgl-host-test.c, the checks of its WebGL mode, from the top of
# the tree.  Last line: glsl-webgl-host-test: PASS or FAIL.
#   sh tests/glsl-webgl-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/glsl-webgl}
mkdir -p "$out"
sanitize="-g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all"

# The drivers' SPIR-V parser, built from the same file.
${CC:-cc} -std=c11 -D_GNU_SOURCE $sanitize -Wall -Wextra -Werror -Isrc -Iinclude -I. \
    -DWEBGL_TEST_FRONT_END -c -o "$out/front-end.o" tests/glsl-webgl-host-test.c ||
	{ echo "glsl-webgl-host-test: FAIL (build)"; exit 1; }
${CC:-cc} -std=c11 $sanitize -Wall -Wextra -Werror -I. -o "$out/test" \
    tests/glsl-webgl-host-test.c userland/desktop/libglesv2/glsl/*.c "$out/front-end.o" -lm -pthread ||
	{ echo "glsl-webgl-host-test: FAIL (build)"; exit 1; }
# A new directory each run, so that only this run's modules are checked.
directory=$(mktemp -d "$out/modules.XXXXXX") || exit 1
status=0
ASAN_OPTIONS=detect_leaks=1 timeout 600 "$out/test" "$directory" || status=1

# Every module of the subscript and size checks is valid SPIR-V for Vulkan 1.0.
modules=0
for module in "$directory"/*.spv; do
	spirv-val --target-env vulkan1.0 "$module" || { echo "FAIL spirv-val $module"; status=1; }
	modules=$((modules + 1))
done
echo "$modules modules checked by spirv-val"
if [ "$modules" -gt 0 ] && [ "$status" -eq 0 ]; then
	echo "glsl-webgl-host-test: PASS"
else
	echo "glsl-webgl-host-test: FAIL"
	exit 1
fi
