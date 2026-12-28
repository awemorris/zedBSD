#!/bin/sh
# Builds the GHCI GSI1 shader compiler and the driver's capability decoding
# with AddressSanitizer for the Linux host and runs
# tests/ghci-load-exec-host-test.c against them, from the top of the tree.
# Last line: how many checks passed and failed; the exit status is 0 when none failed.
#   sh tests/ghci-load-exec-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/ghci-load-exec}
mkdir -p "$out" || exit 1
${CC:-cc} -std=c11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -Wall -Wextra -Werror -Iinclude -Isrc \
    tests/ghci-load-exec-host-test.c \
    src/drivers/gpu/ghci/compiler/gsi1-compile.c \
    src/drivers/gpu/ghci/compiler/gsi1-encode.c \
    src/drivers/gpu/ghci/compiler/gsi1-io.c \
    src/drivers/gpu/ghci/compiler/gsi1-memory.c \
    src/drivers/gpu/ghci/compiler/gsi1-texture.c \
    src/drivers/gpu/ghci/compiler/gsi1-image.c \
    src/drivers/gpu/ghci/compiler/gsi1-schedule.c \
    src/drivers/gpu/ghci/compiler/gsi1-spill.c \
    src/drivers/gpu/ghci/caps.c \
    src/drivers/gpu/ghci/isa.c \
    src/drivers/gpu/compiler/spirv.c \
    src/drivers/gpu/compiler/optimize.c \
    -o "$out/test" ||
	{ echo "ghci-load-exec-host-test: FAIL (build)"; exit 1; }
timeout 60 "$out/test"
