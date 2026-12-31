#!/bin/sh
# Builds and runs tests/wayland-record-pictures-host-test.c, the host test of
# the screen recording's pictures (userland/desktop/wayland/record-pictures.c):
# the frame's copy into the grabs, the lane's NV12 conversion into the slots,
# what is dropped with no slot, and that the main thread never waits.  It runs
# on the host's Vulkan, Mesa's software device (lavapipe) when it is installed,
# with the validation layer's synchronization checks when that is installed.
#
#   sh tests/wayland-record-pictures-host-test.sh [WORKDIR]
#
# Nothing is removed: the program and its output stay in WORKDIR (default
# build/tmp/wayland-record-pictures).  The last line is
# `wayland-record-pictures-host-test: PASS (...)` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-record-pictures}
CC=${CC:-clang}
ICD=/usr/share/vulkan/icd.d/lvp_icd.json
LAYER=/usr/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json
W=$ROOT/userland/desktop/wayland
mkdir -p "$WORK"

if ! "$CC" -std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-unused-const-variable -Wno-unused-parameter \
    -I"$ROOT" -I"$W" \
    "$ROOT/tests/wayland-record-pictures-host-test.c" "$ROOT/tests/record-nv12-reference.c" \
    "$W/record-pictures.c" "$W/record-nv12.c" "$W/draw-list.c" "$W/lane.c" "$W/threads.c" \
    -lvulkan -lpthread -o "$WORK/test"; then
	echo "the test DID NOT BUILD"
	echo "wayland-record-pictures-host-test: FAIL"
	exit 1
fi

# The software device, the same on every host.
if [ -f "$ICD" ]; then
	VK_ICD_FILENAMES=$ICD
	VK_DRIVER_FILES=$ICD
	export VK_ICD_FILENAMES VK_DRIVER_FILES
fi

# The validation layer, with its synchronization checks, when installed.
if [ -f "$LAYER" ]; then
	VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
	VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT
	export VK_INSTANCE_LAYERS VK_LAYER_ENABLES
fi

timeout 900 "$WORK/test" > "$WORK/output.txt" 2>&1
status=$?
cat "$WORK/output.txt"
errors=$(grep -c 'Validation Error' "$WORK/output.txt")
if [ "$status" -ne 0 ] || [ "$errors" -ne 0 ]; then
	echo "validation errors: $errors"
	echo "wayland-record-pictures-host-test: FAIL"
	exit 1
fi
exit 0
