#!/bin/sh
# Builds the GLSL compiler (userland/desktop/libglesv2/glsl) and the GPU
# drivers' SPIR-V parser (src/drivers/gpu/compiler/spirv.c) with
# AddressSanitizer and UndefinedBehaviorSanitizer for the Linux host and runs
# tests/spirv-dynamic-index-host-test.c, which runs the IR a shader with
# run-time indices is lowered to, from the top of the tree.  Last line:
# spirv-dynamic-index-host-test: PASS or FAIL.
#   sh tests/spirv-dynamic-index-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/spirv-dynamic-index}
mkdir -p "$out"
sanitize="-g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all"

# The parser and the IR interpreter, then the compiler and the expectations.
${CC:-cc} -std=c11 -D_GNU_SOURCE $sanitize -Wall -Wextra -Werror -Isrc -Iinclude -I. \
    -DDYNAMIC_TEST_FRONT_END -c -o "$out/front-end.o" tests/spirv-dynamic-index-host-test.c ||
	{ echo "spirv-dynamic-index-host-test: FAIL (build)"; exit 1; }
${CC:-cc} -std=c11 $sanitize -Wall -Wextra -Werror -I. -o "$out/test" \
    tests/spirv-dynamic-index-host-test.c userland/desktop/libglesv2/glsl/*.c "$out/front-end.o" -lm -pthread ||
	{ echo "spirv-dynamic-index-host-test: FAIL (build)"; exit 1; }
if ASAN_OPTIONS=detect_leaks=1 timeout 600 "$out/test"; then
	echo "spirv-dynamic-index-host-test: PASS"
	exit 0
fi
echo "spirv-dynamic-index-host-test: FAIL"
exit 1
