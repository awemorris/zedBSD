#!/bin/sh
# Builds the GHCI command encoders and the address allocator
# (src/drivers/gpu/ghci/cmd.c, range.c) with AddressSanitizer for the Linux
# host and runs tests/ghci-encode-bounds-host-test.c against them, from the
# top of the tree.
# Last line: how many checks passed and failed; the exit status is 0 when none failed.
#   sh tests/ghci-encode-bounds-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/ghci-encode-bounds}
mkdir -p "$out"
${CC:-cc} -std=c11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Wall -Wextra -Werror -Iinclude -Isrc \
    tests/ghci-encode-bounds-host-test.c src/drivers/gpu/ghci/cmd.c src/drivers/gpu/ghci/range.c -o "$out/test" ||
	{ echo "ghci-encode-bounds-host-test: FAIL (build)"; exit 1; }
timeout 300 "$out/test"
