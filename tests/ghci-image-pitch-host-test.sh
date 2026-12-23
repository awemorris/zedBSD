#!/bin/sh
# Builds the GHCI Vulkan executor's draw targets and descriptors
# (src/drivers/gpu/ghci/vk/vk-execute.c and vk-layout.c, compiled within
# tests/ghci-image-pitch-host-test.c) for the Linux host and checks their row
# pitches, from the top of the tree.  The linker drops the functions the test
# does not reach, so the rest of the driver is not needed.
# Last line: how many checks passed and failed; the exit status is 0 when none failed.
#   sh tests/ghci-image-pitch-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/ghci-image-pitch}
mkdir -p "$out" || exit 1
${CC:-cc} -std=c11 -O1 -g -DKERN_USER_ABI_LP64 -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -Wall -Wextra -Werror -Iinclude -Isrc \
    tests/ghci-image-pitch-host-test.c src/drivers/gpu/ghci/cmd.c src/drivers/gpu/ghci/vk/vk-format.c -o "$out/test" ||
	{ echo "ghci-image-pitch-host-test: FAIL (build)"; exit 1; }
timeout 60 "$out/test"
