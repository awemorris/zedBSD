#!/bin/sh
# Builds the start of a subpass of the GHCI Vulkan executor
# (src/drivers/gpu/ghci/vk/vk-execute.c, compiled within
# tests/ghci-stencil-load-host-test.c) for the Linux host and checks the
# depth and stencil operations it asks the GPU for, from the top of the tree.
# The rest of the driver, which the test does not reach, is left undefined.
# Last line: how many checks passed and failed; the exit status is 0 when none failed.
#   sh tests/ghci-stencil-load-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/ghci-stencil-load}
mkdir -p "$out" || exit 1
${CC:-cc} -std=c11 -O1 -g -DKERN_USER_ABI_LP64 -ffunction-sections -fdata-sections \
    -no-pie -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
    -Wall -Wextra -Werror -Wno-maybe-uninitialized -Iinclude -Isrc \
    tests/ghci-stencil-load-host-test.c src/drivers/gpu/ghci/cmd.c src/drivers/gpu/ghci/vk/vk-format.c -o "$out/test" ||
	{ echo "ghci-stencil-load-host-test: FAIL (build)"; exit 1; }
timeout 60 "$out/test"
