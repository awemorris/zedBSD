#!/bin/sh
# Builds and runs tests/wayland-record-window-host-test.c, the host test of one
# window's recording picture (userland/desktop/wayland/record-window.c), with
# ASan.  It runs on the host's Vulkan, Mesa's software device (lavapipe) when
# it is installed, with the validation layer's synchronization checks when
# that is installed.
#
#   sh tests/wayland-record-window-host-test.sh [WORKDIR]
#
# Nothing is removed: the program and its output stay in WORKDIR (default
# build/tmp/wayland-record-window).  The last line is
# `wayland-record-window-host-test: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-record-window}
CC=${CC:-clang}
ICD=/usr/share/vulkan/icd.d/lvp_icd.json
LAYER=/usr/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json
W=$ROOT/userland/desktop/wayland
mkdir -p "$WORK"

# compose.c is included by the test; what the drawing does not reach stays unresolved.
if ! "$CC" -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function \
    -fsanitize=address -no-pie -Wl,--unresolved-symbols=ignore-all \
    -I"$ROOT" -I"$W" -I"$ROOT/apps/keiland/include" \
    "$ROOT/tests/wayland-record-window-host-test.c" "$W/record-window.c" "$W/popup.c" "$W/subsurface.c" \
    "$W/compose-bind.c" "$W/draw-list.c" "$W/batch.c" "$W/shm.c" "$W/secret-log.c" "$W/input-secret.c" "$W/heads.c" "$W/client-units.c" \
    -lvulkan -lm -pthread -o "$WORK/test"; then
	echo "the test DID NOT BUILD"
	echo "wayland-record-window-host-test: FAIL"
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

# The compositor's objects live to the end of the run: leaks are not under test.
ASAN_OPTIONS=detect_leaks=0 timeout 900 "$WORK/test" > "$WORK/output.txt" 2>&1
status=$?
cat "$WORK/output.txt"
errors=$(grep -c 'Validation Error' "$WORK/output.txt")
if [ "$status" -ne 0 ] || [ "$errors" -ne 0 ]; then
	echo "validation errors: $errors"
	echo "wayland-record-window-host-test: FAIL"
	exit 1
fi
echo "wayland-record-window-host-test: PASS"
exit 0
