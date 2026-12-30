#!/bin/sh
# Builds and runs tests/record-nv12-host-test.c, the host test of the screen
# recording's NV12 pass (userland/desktop/wayland/record-nv12.c): every byte
# the GPU writes against the CPU's computation, at the sizes and channel orders
# recorded, the fitted sizes, the limit of sources and a target imported from
# another device.  It runs on the host's Vulkan, Mesa's software device
# (lavapipe) when it is installed.
#
#   sh tests/record-nv12-host-test.sh [WORKDIR]
#
# Nothing is removed: the program stays in WORKDIR (default
# build/tmp/record-nv12).  The last line is `record-nv12-host-test: PASS` or
# FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/record-nv12}
CC=${CC:-clang}
ICD=/usr/share/vulkan/icd.d/lvp_icd.json
mkdir -p "$WORK"

if ! "$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -Wno-unused-const-variable \
    -I"$ROOT" -I"$ROOT/userland/desktop/wayland" \
    "$ROOT/tests/record-nv12-host-test.c" "$ROOT/tests/record-nv12-reference.c" \
    "$ROOT/userland/desktop/wayland/record-nv12.c" -lvulkan -o "$WORK/test"; then
	echo "the test DID NOT BUILD"
	echo "record-nv12-host-test: FAIL"
	exit 1
fi

# The software device, the same on every host.
if [ -f "$ICD" ]; then
	VK_ICD_FILENAMES=$ICD
	VK_DRIVER_FILES=$ICD
	export VK_ICD_FILENAMES VK_DRIVER_FILES
fi

if timeout 900 "$WORK/test"; then
	echo "record-nv12-host-test: PASS"
	exit 0
fi
echo "record-nv12-host-test: FAIL"
exit 1
