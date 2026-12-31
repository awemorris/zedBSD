#!/bin/sh
#
# The framebuffers and renderbuffers of WebGL's layer on the host: its sources,
# the maker of shared images and the shared images are compiled and linked with
# zedBSD's libEGL and libGLESv2 (the gles-host goal of apps/browser/linux), and
# tests/webgl-framebuffer-host-test.c draws into the page's framebuffers over lavapipe.  With the Vulkan
# validation layer installed its messages fail the run.  From the top of the tree:
#
#   sh tests/webgl-framebuffer-host-test.sh [OUTDIR]
#   SANITIZE=address,undefined sh tests/webgl-framebuffer-host-test.sh    (the libraries and the test sanitized)
#
# The last line is "webgl-framebuffer-host-test: PASS" or "... FAIL".
#
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
name=webgl-framebuffer-host-test
sanitize=${SANITIZE:-}
out=${1:-build/tmp/$name${sanitize:+-$(echo "$sanitize" | tr ',' '-')}}
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
lib=$out/linux
mkdir -p "$out" || exit 1
engine=userland/desktop/libbrowser

# The libraries of EGL and OpenGL ES, then the headers the engine's sources read.
make -j3 -f apps/browser/linux/Makefile gles-host MIKUSCAPE_LINUX_BUILD="$lib" \
	MIKUSCAPE_LINUX_SANITIZE="$sanitize" > "$out/build.log" 2>&1 ||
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
flags=
if [ -n "$sanitize" ]; then
	flags="-fsanitize=$sanitize -fno-omit-frame-pointer"
fi
# The flags of the sanitizers are split into words on purpose.
# shellcheck disable=SC2086
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -DVM_HEAP_NEW=1 -O1 -g -Wall -Wextra -Werror -Wno-maybe-uninitialized $flags \
	-ffunction-sections -fdata-sections -I. -Iapps/keiland/include -I$engine -I"$lib/include" \
	tests/$name.c $engine/webgl/*.c $engine/gpu/share.c $engine/gpu/share-fd-posix.c \
	$engine/gpu/session.c $engine/base/thread.c $engine/base/once.c userland/tests/browser-threads/threads-posix.c \
	$engine/paint/shared-image.c $engine/image/decode.c -Wl,--gc-sections \
	-L"$lib/lib" -Wl,-rpath,"$lib/lib" -Wl,-rpath-link,"$lib/lib" \
	-l:libzed-gles.so -l:libzed-egl.so -l:libvulkan.so.1 -lpthread -lm -ldl -o "$out/test" > "$out/test-build.log" 2>&1 ||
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
# A sanitizer cannot run a library the Vulkan loader of Linux's build opens with RTLD_DEEPBIND.
if [ -n "$sanitize" ]; then
	KEILAND_VULKAN_NO_DEEPBIND=1
	export KEILAND_VULKAN_NO_DEEPBIND
fi
status=0
timeout 900 "$out/test" > "$out/test.log" 2>&1 || status=1
cat "$out/test.log"
if grep -qE 'ERROR: AddressSanitizer|ERROR: LeakSanitizer|WARNING: ThreadSanitizer|runtime error:' "$out/test.log"; then
	echo "$name: a sanitizer reported a problem"
	status=1
fi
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
