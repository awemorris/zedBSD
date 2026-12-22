#!/bin/sh
# Builds the SPIR-V rewrites a parse runs before it reads a module
# (src/drivers/gpu/compiler/spirv-lower-image.inc, spirv-lower-input.inc and
# spirv-inline.inc) with AddressSanitizer for the Linux host and runs
# tests/spirv-lower-host-test.c against them, from the top of the tree.  The
# build is not optimized, so that a read past a module is not folded away.
# Last line: spirv-lower-host-test: PASS or FAIL.
#   sh tests/spirv-lower-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/spirv-lower}
mkdir -p "$out"
${CC:-cc} -std=c11 -O0 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Wall -Wextra -Werror -Isrc -Iinclude -I. \
    tests/spirv-lower-host-test.c -o "$out/test" -lm ||
	{ echo "spirv-lower-host-test: FAIL (build)"; exit 1; }
if ASAN_OPTIONS=detect_leaks=1:detect_stack_use_after_return=0 timeout 300 "$out/test"; then
	echo "spirv-lower-host-test: PASS"
	exit 0
fi
echo "spirv-lower-host-test: FAIL"
exit 1
