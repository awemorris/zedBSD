#!/bin/sh
# Builds and runs tests/libvulkan-flush-host-test.c, the host test of libvulkan's
# mapped memory ranges with a CPU whose caches can be cleaned.
#
#   sh tests/libvulkan-flush-host-test.sh [WORKDIR]
#
# Nothing is removed: the program stays in WORKDIR (default build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libvulkan-flush}
CC=${CC:-clang}
mkdir -p "$WORK/vulkan-include"
[ -e "$WORK/vulkan-include/vulkan" ] || ln -s "$ROOT/include/libc/vulkan" "$WORK/vulkan-include/vulkan"

# The test includes libvulkan's memory.c; only the paths it reaches are linked.
if ! "$CC" -std=gnu11 -O2 -D_GNU_SOURCE -DKERN_USER_ABI_LP64 -Wall -Wextra -Werror -Wno-unused-parameter \
    -DVULKAN_NONCOHERENT_FLUSH=1 -DVULKAN_CACHE_FLUSH_TESTING \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$WORK/vulkan-include" -I"$ROOT/include" -I"$ROOT" -I"$ROOT/userland/desktop/libvulkan" \
    "$ROOT/tests/libvulkan-flush-host-test.c" -pthread -o "$WORK/test"; then
	echo "the test DID NOT BUILD"
	exit 1
fi

# Reports the test's own verdict.
timeout 300 "$WORK/test"
