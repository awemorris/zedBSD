#!/bin/sh
# Builds and runs the host tests of libvulkan's VP9 decode: the wire
# (tests/vulkan-video-vp9-host-test.c, whose records are read back by the
# reader the GPU drivers share, tests/vulkan-video-vp9-host-read.c with
# src/drivers/gpu/video/vp9-picture.c), and what a device offers and takes
# (tests/vulkan-video-vp9-host-device.c).
#
#   sh tests/vulkan-video-vp9-host-test.sh [WORKDIR]
#
# Nothing is removed: the program stays in WORKDIR (default build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/vulkan-video-vp9}
CC=${CC:-clang}
LIB=$ROOT/userland/desktop/libvulkan
CFLAGS="-O1 -g -DKERN_USER_ABI_LP64 -Wall -Wextra -Werror -Wno-unused-parameter -ffunction-sections -fdata-sections"
SANITIZE="-fsanitize=address,undefined -fno-sanitize-recover=all"
mkdir -p "$WORK/vulkan-include" || exit 1
[ -e "$WORK/vulkan-include/vulkan" ] || ln -s "$ROOT/include/libc/vulkan" "$WORK/vulkan-include/vulkan"

# The reader and the kernel's common part see the kernel's headers only, so
# they are compiled apart from libvulkan's side and joined by the bytes.
for source in tests/vulkan-video-vp9-host-read.c src/drivers/gpu/video/vp9-picture.c src/drivers/gpu/i915/vk/vk-codec.c; do
	object=$WORK/$(basename "$source" .c).o
	if ! "$CC" -std=c11 $CFLAGS $SANITIZE -I"$ROOT/include" -I"$ROOT/src" -I"$ROOT" -idirafter "$ROOT/include/libc" \
	    -c "$ROOT/$source" -o "$object"; then
		echo "the test DID NOT BUILD"
		exit 1
	fi
done

# The test includes video.c; the protocol's writer, reader and encoders are
# linked, and only the paths the test reaches are kept.
if ! "$CC" -std=gnu11 -D_GNU_SOURCE $CFLAGS $SANITIZE -Wl,--gc-sections \
    -I"$WORK/vulkan-include" -I"$ROOT/include" -I"$ROOT" -I"$LIB" \
    "$ROOT/tests/vulkan-video-vp9-host-test.c" "$LIB/wire.c" "$LIB/objects.c" "$LIB/codec.c" \
    "$WORK/vulkan-video-vp9-host-read.o" "$WORK/vp9-picture.o" "$WORK/vk-codec.o" \
    -pthread -o "$WORK/test"; then
	echo "the test DID NOT BUILD"
	exit 1
fi

# The offer and the device check include instance.c, device.c and
# external-properties.c.
if ! "$CC" -std=gnu11 -D_GNU_SOURCE $CFLAGS $SANITIZE -Wl,--gc-sections \
    -I"$WORK/vulkan-include" -I"$ROOT/include" -I"$ROOT" -I"$LIB" \
    "$ROOT/tests/vulkan-video-vp9-host-device.c" "$LIB/wire.c" "$LIB/objects.c" "$LIB/codec.c" "$LIB/dispatch.c" \
    -pthread -o "$WORK/test-device"; then
	echo "the test DID NOT BUILD"
	exit 1
fi

# Reports the tests' own verdicts.
status=0
timeout 300 "$WORK/test" || status=1
timeout 300 "$WORK/test-device" || status=1
exit $status
