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

${CC:-cc} -std=c11 $sanitize -Wall -Wextra -Werror -I. -o "$out/test" \
    tests/glsl-webgl-host-test.c userland/desktop/libglesv2/glsl/*.c -lm -pthread ||
	{ echo "glsl-webgl-host-test: FAIL (build)"; exit 1; }
if ASAN_OPTIONS=detect_leaks=1 timeout 600 "$out/test"; then
	echo "glsl-webgl-host-test: PASS"
else
	echo "glsl-webgl-host-test: FAIL"
	exit 1
fi
