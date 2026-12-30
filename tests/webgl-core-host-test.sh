#!/bin/sh
#
# WebGL's layer (userland/desktop/libbrowser/webgl/) on the host: its sources,
# the maker of shared images and the shared images are compiled and linked with
# zedBSD's libEGL and libGLESv2 (the gles-host goal of apps/browser/linux), and
# tests/webgl-core-host-test.c draws with them over lavapipe.  With the Vulkan
# validation layer installed its messages fail the run.  From the top of the tree:
#
#   sh tests/webgl-core-host-test.sh [OUTDIR]
#
# The last line is "webgl-core-host-test: PASS" or "... FAIL".
#
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
name=webgl-core-host-test
out=${1:-build/tmp/$name}
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
lib=$out/linux
mkdir -p "$out" || exit 1
engine=userland/desktop/libbrowser

# The libraries of EGL and OpenGL ES, then the headers the engine's sources read.
make -j3 -f apps/browser/linux/Makefile gles-host MIKUSCAPE_LINUX_BUILD="$lib" > "$out/build.log" 2>&1 ||
	{ tail -20 "$out/build.log"; echo "$name: FAIL (libraries)"; exit 1; }
copies=$(make -s -f apps/browser/linux/Makefile MIKUSCAPE_LINUX_BUILD="$lib" \
	--eval='print-copies: ; @echo $(MIKUSCAPE_LINUX_HEADER_COPIES)' print-copies) ||
	{ echo "$name: FAIL (headers)"; exit 1; }
# The copies' names are split into words on purpose.
# shellcheck disable=SC2086
make -j3 -f apps/browser/linux/Makefile MIKUSCAPE_LINUX_BUILD="$lib" $copies >> "$out/build.log" 2>&1 ||
	{ tail -20 "$out/build.log"; echo "$name: FAIL (headers)"; exit 1; }

# The layer and what it links, compiled with the test.  The sections that the test does not reach are dropped,
# so that of the shared images and the image decoder only what a maker uses is linked.
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -DVM_HEAP_NEW=1 -O1 -g -Wall -Wextra -Werror -Wno-maybe-uninitialized \
	-ffunction-sections -fdata-sections -I. -Iapps/keiland/include -I$engine -I"$lib/include" \
	tests/$name.c $engine/webgl/*.c $engine/gpu/share.c $engine/gpu/share-fd-posix.c \
	$engine/paint/shared-image.c $engine/image/decode.c -Wl,--gc-sections \
	-L"$lib/lib" -Wl,-rpath,"$lib/lib" -Wl,-rpath-link,"$lib/lib" \
	-l:libzed-gles.so -l:libzed-egl.so -l:libvulkan.so.1 -lpthread -lm -o "$out/test" > "$out/test-build.log" 2>&1 ||
	{ cat "$out/test-build.log"; echo "$name: FAIL (build)"; exit 1; }

# The run: lavapipe, with the validation layer when the host has it.
VK_DRIVER_FILES=${VK_DRIVER_FILES:-/usr/share/vulkan/icd.d/lvp_icd.json}
export VK_DRIVER_FILES
if [ -f /usr/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json ]; then
	VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
	export VK_INSTANCE_LAYERS
	echo "$name: validation layer on"
else
	echo "$name: no validation layer on this host"
fi
status=0
timeout 900 "$out/test" > "$out/test.log" 2>&1 || status=1
cat "$out/test.log"
if grep -qE 'Validation (Error|Warning)|VUID-|UNASSIGNED-' "$out/test.log"; then
	echo "$name: the validation layer reported a problem"
	status=1
fi
if [ $status -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
