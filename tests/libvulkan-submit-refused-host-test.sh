#!/bin/sh
# Builds and runs tests/libvulkan-submit-refused-host-test.c, the host test of
# libvulkan's submission of a command buffer whose deferred End failed.
#
#   sh tests/libvulkan-submit-refused-host-test.sh [WORKDIR]
#
# Nothing is removed: the program stays in WORKDIR (default build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libvulkan-submit-refused}
CC=${CC:-clang}
LIB=$ROOT/userland/desktop/libvulkan
mkdir -p "$WORK/vulkan-include"
[ -e "$WORK/vulkan-include/vulkan" ] || ln -s "$ROOT/include/libc/vulkan" "$WORK/vulkan-include/vulkan"

# The test includes commands.c; queue.c and the protocol's writer, reader and
# encoders are linked, and only the paths the test reaches are kept.
if ! "$CC" -std=gnu11 -O1 -g -D_GNU_SOURCE -DKERN_USER_ABI_LP64 -Wall -Wextra -Werror -Wno-unused-parameter \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$WORK/vulkan-include" -I"$ROOT/include" -I"$ROOT" -I"$LIB" \
    "$ROOT/tests/libvulkan-submit-refused-host-test.c" "$LIB/queue.c" "$LIB/wire.c" "$LIB/objects.c" "$LIB/codec.c" \
    -pthread -o "$WORK/test"; then
	echo "the test DID NOT BUILD"
	exit 1
fi

# Reports the test's own verdict.
timeout 300 "$WORK/test"
