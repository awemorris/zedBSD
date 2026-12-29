#!/bin/sh
# Host tests for StratoHAL's Vulkan 2D renderer on lavapipe (off-screen).
# Run from the repository root:
#   sh userland/desktop/libstrato/strato/tests/vkrender-test.sh [OUT_DIR]

set -eu

out=${1:-build/tmp/vkrender-test}
here=$(dirname "$0")
src=userland/desktop/libstrato/strato/src
inc=userland/desktop/libstrato/strato/include

mkdir -p "$out"

cc -std=gnu17 -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
	-DHAL_TARGET_ZEDBSD -I. -I"$inc" -I"$src" \
	"$here/vkrender-test.c" "$src/vkrender.c" "$src/vkdraw.c" \
	-lvulkan -lm -o "$out/vkrender-test"

if [ -f /usr/share/vulkan/icd.d/lvp_icd.json ]; then
	export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json
	export VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json
fi

echo "== lavapipe + ASan/UBSan"
"$out/vkrender-test"

if [ -f /usr/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json ]; then
	echo "== lavapipe + khronos validation"
	VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation ASAN_OPTIONS=detect_leaks=0 "$out/vkrender-test" > "$out/val.log" 2>&1
	cat "$out/val.log"
	if grep -q 'Validation Error' "$out/val.log"; then
		echo "ERROR: Vulkan validation errors detected" >&2
		exit 1
	fi
fi
