#!/bin/sh
# Builds the GHCI GSI1 shader compiler with AddressSanitizer for the Linux
# host and runs tests/ghci-gsi1-end-padding-host-test.c against it, from
# the top of the tree.
# Last line: how many checks passed and failed; the exit status is 0 when none failed.
#   sh tests/ghci-gsi1-end-padding-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/ghci-gsi1-end-padding}
mkdir -p "$out" || exit 1
${CC:-cc} -std=c11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -Wall -Wextra -Werror -Iinclude -Isrc \
    tests/ghci-gsi1-end-padding-host-test.c \
    src/drivers/gpu/ghci/compiler/gsi1-compile.c \
    src/drivers/gpu/ghci/compiler/gsi1-encode.c \
    src/drivers/gpu/ghci/compiler/gsi1-io.c \
    src/drivers/gpu/ghci/compiler/gsi1-memory.c \
    src/drivers/gpu/ghci/compiler/gsi1-texture.c \
    src/drivers/gpu/ghci/compiler/gsi1-image.c \
    src/drivers/gpu/ghci/compiler/gsi1-schedule.c \
    src/drivers/gpu/ghci/compiler/gsi1-spill.c \
    -o "$out/test" ||
	{ echo "ghci-gsi1-end-padding-host-test: FAIL (build)"; exit 1; }
timeout 60 "$out/test"
