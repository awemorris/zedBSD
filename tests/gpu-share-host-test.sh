#!/bin/sh
#
# Shared images (userland/desktop/libbrowser/gpu/share.h) on the host: an image
# made by the maker is drawn by one Vulkan device and read by another, both on
# lavapipe, with AddressSanitizer and UndefinedBehaviorSanitizer and, where it
# is installed, the Khronos validation layer.
#
#   sh tests/gpu-share-host-test.sh
#
# The last line is "gpu-share-host-test: PASS" or "... FAIL".
#
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
set -u

cd "$(dirname -- "$0")/.." || exit 1
out=build/tmp/gpu-share-host-test
mkdir -p "$out"

gcc -std=gnu11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	-Iuserland/desktop/libbrowser -o "$out/test" \
	tests/gpu-share-host-test.c userland/desktop/libbrowser/gpu/share.c userland/desktop/libbrowser/gpu/share-fd-posix.c \
	-l:libvulkan.so.1 >"$out/build.log" 2>&1
if [ $? -ne 0 ]; then
	cat "$out/build.log"
	echo 'gpu-share-host-test: FAIL (build)'
	exit 1
fi

layers=''
if [ -f /usr/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json ]; then
	layers=VK_LAYER_KHRONOS_validation
fi

# The loader and the driver keep memory until the process ends, so leaks are not looked for.
VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json VK_INSTANCE_LAYERS=$layers ASAN_OPTIONS=detect_leaks=0 \
	timeout 600 "$out/test" >"$out/run.log" 2>&1
status=$?
cat "$out/run.log"
errors=$(grep -c 'Validation Error' "$out/run.log")
echo "validation layer: ${layers:-not installed}, errors: $errors"
if [ "$status" -ne 0 ] || [ "$errors" -ne 0 ]; then
	echo 'gpu-share-host-test: FAIL'
	exit 1
fi
echo 'gpu-share-host-test: PASS'
