#!/bin/sh
# Builds zedBSD's libEGL and libGLESv2 for Linux (the gles-host goal) and runs
# tests/gles-texture-update-host-test.c over the host's lavapipe, from the top of the tree.  With the Vulkan
# validation layer installed its messages fail the run.  Last line: gles-texture-update-host-test: PASS or FAIL.
#   sh tests/gles-texture-update-host-test.sh [OUTDIR]
#   SANITIZE=address,undefined sh tests/gles-texture-update-host-test.sh    (the libraries and the test sanitized)
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
name=gles-texture-update-host-test
sanitize=${SANITIZE:-}
out=${1:-build/tmp/$name${sanitize:+-$(echo "$sanitize" | tr ',' '-')}}
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
lib=$out/linux
mkdir -p "$out" || exit 1

# The libraries, then the test against them.
make -j3 -f apps/browser/linux/Makefile gles-host MIKUSCAPE_LINUX_BUILD="$lib" \
	MIKUSCAPE_LINUX_SANITIZE="$sanitize" > "$out/build.log" 2>&1 ||
	{ tail -20 "$out/build.log"; echo "$name: FAIL"; exit 1; }
flags=
if [ -n "$sanitize" ]; then
	flags="-fsanitize=$sanitize -fno-omit-frame-pointer"
fi
# The flags of the sanitizers are split into words on purpose.
# shellcheck disable=SC2086
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $flags -I"$lib/include" -Iapps/keiland/include \
	tests/$name.c -o "$out/test" -L"$lib/lib" -Wl,-rpath,"$lib/lib" -Wl,-rpath-link,"$lib/lib" \
	-l:libzed-gles.so -l:libzed-egl.so -l:libvulkan.so.1 -ldl > "$out/test-build.log" 2>&1 ||
	{ cat "$out/test-build.log"; echo "$name: FAIL"; exit 1; }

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
timeout 600 "$out/test" > "$out/test.log" 2>&1 || status=1
cat "$out/test.log"
if grep -qE 'ERROR: AddressSanitizer|ERROR: LeakSanitizer|runtime error:' "$out/test.log"; then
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
