#!/bin/sh
# Builds the SPIR-V parser (src/drivers/gpu/compiler/spirv.c) with
# AddressSanitizer for the Linux host and runs
# tests/spirv-frontend-host-test.c against it, from the top of the tree.
# Last line: spirv-frontend-host-test: PASS or FAIL.
#   sh tests/spirv-frontend-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/spirv-frontend}
mkdir -p "$out"
${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Wall -Wextra -Werror -Isrc -Iinclude -I. \
    tests/spirv-frontend-host-test.c -o "$out/test" ||
	{ echo "spirv-frontend-host-test: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=1 timeout 300 "$out/test"
