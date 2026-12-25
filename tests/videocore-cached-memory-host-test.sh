#!/bin/sh
# Builds and runs tests/videocore-cached-memory-host-test.c, the host test of the
# VideoCore driver's cached memory type on the V3D 7.1.
#
#   sh tests/videocore-cached-memory-host-test.sh [WORKDIR]
#
# Nothing is removed: the program stays in WORKDIR (default build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/videocore-cached-memory}
CC=${CC:-clang}
mkdir -p "$WORK"

# The test's parts include vk/vulkan-resource.c, vk/vulkan-video-hevc.c and render-device.c, and link
# the other driver sources, under the sanitizers.
if ! "$CC" -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-parameter \
    -DCONFIG_DRIVER_RPI5_GPU=1 \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$ROOT" -I"$ROOT/include" -I"$ROOT/src" \
    "$ROOT/tests/videocore-cached-memory-host-test.c" \
    "$ROOT/tests/videocore-cached-memory-hevc-part.c" \
    "$ROOT/tests/videocore-cached-memory-export-part.c" \
    "$ROOT/src/drivers/gpu/videocore/share.c" \
    "$ROOT/src/drivers/gpu/videocore/vk/vulkan-memory.c" \
    "$ROOT/src/drivers/gpu/videocore/vk/vulkan-query.c" \
    "$ROOT/src/drivers/gpu/videocore/buffer.c" \
    "$ROOT/src/drivers/gpu/videocore/v3d-memory.c" \
    "$ROOT/src/drivers/gpu/i915/vk/vk-codec.c" \
    -o "$WORK/test"; then
	echo "the test DID NOT BUILD"
	exit 1
fi

# Reports the test's own verdict.  The fake registry destroys nothing, so the leak check is off.
ASAN_OPTIONS=detect_leaks=0 timeout 300 "$WORK/test"
