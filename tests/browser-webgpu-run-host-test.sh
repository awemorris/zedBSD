#!/bin/sh
# Checks WebGPU's Vulkan code (libbrowser/webgpu/run*.c) on lavapipe with the
# Khronos validation layer, whose messages have to be none.
# With --tsan the same checks run under ThreadSanitizer, whose reports have to be none.
# Last line: browser-webgpu-run-host-test: PASS, NOT RUN (no lavapipe or no layer) or FAIL.
#   sh tests/browser-webgpu-run-host-test.sh [--tsan] [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
root=$(pwd)
sanitize=""
if [ "${1:-}" = "--tsan" ]; then
	sanitize="-fsanitize=thread -DRUN_UNDER_TSAN"
	shift
fi
work=${1:-$root/build/tmp/browser-webgpu-run-host-test}
name=browser-webgpu-run-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

icd=/usr/share/vulkan/icd.d/lvp_icd.json
layer=/usr/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json
if [ ! -f "$icd" ]; then
	echo "$name: NOT RUN"
	exit 0
fi
if [ ! -f "$layer" ]; then
	echo "$name: NOT RUN"
	exit 0
fi

cc=${CC:-clang}
directory=userland/desktop/libbrowser
includes="-I. -I$directory -Itests -Iapps/keiland/include"
cflags="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fno-omit-frame-pointer $sanitize"

# The sources under test and what they link, one a line.
sources="
tests/browser-webgpu-run-host-test.c
tests/browser-webgpu-run-submit-cases.c
tests/browser-webgpu-run-thread-cases.c
$directory/webgpu/buffer.c
$directory/webgpu/client.c
$directory/webgpu/client-buffer.c
$directory/webgpu/device.c
$directory/webgpu/dispatch.c
$directory/webgpu/error.c
$directory/webgpu/layout-object.c
$directory/webgpu/layout-shape.c
$directory/webgpu/object.c
$directory/webgpu/session.c
$directory/webgpu/stream.c
$directory/webgpu/usage.c
$directory/webgpu/wait.c
$directory/webgpu/run.c
$directory/webgpu/run-barrier.c
$directory/webgpu/run-buffer.c
$directory/base/hash.c
$directory/webgpu/run-device.c
$directory/webgpu/run-format.c
$directory/webgpu/run-memory.c
$directory/webgpu/run-retire.c
$directory/webgpu/run-staging.c
$directory/webgpu/run-submit.c
$directory/webgpu/format.c
$directory/webgpu/limits.c
$directory/gpu/session.c
$directory/gpu/share.c
$directory/gpu/share-fd-posix.c
$directory/base/thread.c
$directory/base/once.c
$directory/base/vector.c
userland/tests/browser-threads/threads-posix.c
"

# The calls the test refuses or watches.
wraps="-Wl,--wrap=vkQueueSubmit -Wl,--wrap=vkWaitForFences -Wl,--wrap=vkDestroyBuffer -Wl,--wrap=vkCmdFillBuffer"

# The lists of sources and wraps are split into words on purpose.
# shellcheck disable=SC2086
"$cc" $cflags $includes $sources $wraps -lvulkan -lpthread -o "$work/test" || {
	echo "$name: FAIL (build)"
	exit 1
}

VK_DRIVER_FILES=$icd
VK_ICD_FILENAMES=$icd
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
VK_LAYER_REPORT_FLAGS=error,warn
export VK_DRIVER_FILES VK_ICD_FILENAMES VK_INSTANCE_LAYERS VK_LAYER_REPORT_FLAGS

# The layer has to be watching: one mistake on purpose must be heard.
timeout 600 "$work/test" --provoke > "$work/provoke.log" 2>&1 || {
	cat "$work/provoke.log"
	echo "$name: FAIL (provoke)"
	exit 1
}
if ! grep -q 'Validation Error' "$work/provoke.log"; then
	cat "$work/provoke.log"
	echo "$name: FAIL (the validation layer is silent)"
	exit 1
fi

if [ -n "$sanitize" ]; then
	TSAN_OPTIONS="suppressions=$root/tests/browser-webgpu-run-tsan.supp halt_on_error=0"
	export TSAN_OPTIONS
fi
timeout 900 "$work/test" > "$work/test.log" 2>&1
status=$?
cat "$work/test.log"
messages=$(grep -cE 'Validation (Error|Warning)|UNASSIGNED-' "$work/test.log")
echo "validation messages: $messages"
races=$(grep -c 'WARNING: ThreadSanitizer' "$work/test.log")
if [ -n "$sanitize" ]; then
	echo "thread sanitizer reports: $races"
fi
if [ "$status" -ne 0 ] || [ "$messages" -ne 0 ] || [ "$races" -ne 0 ]; then
	echo "$name: FAIL (status $status)"
	exit 1
fi
echo "$name: PASS"
exit 0
