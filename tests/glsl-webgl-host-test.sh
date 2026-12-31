#!/bin/sh
# Builds the GLSL compiler (userland/desktop/libglesv2/glsl) with
# AddressSanitizer and UndefinedBehaviorSanitizer for the Linux host and runs
# tests/glsl-webgl-host-test.c, the checks of its WebGL mode, from the top of
# the tree; then builds zedBSD's libEGL and libGLESv2 (the gles-host goal of
# apps/browser/linux, sanitized with SANITIZE) and draws with shaders of long
# loops on lavapipe.  Last line: glsl-webgl-host-test: PASS or FAIL.
#   sh tests/glsl-webgl-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/glsl-webgl${SANITIZE:+-$(echo "$SANITIZE" | tr ',' '-')}}
mkdir -p "$out"
sanitize="-g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all"

# The drivers' SPIR-V parser, built from the same file.
${CC:-cc} -std=c11 -D_GNU_SOURCE $sanitize -Wall -Wextra -Werror -Isrc -Iinclude -I. \
    -DWEBGL_TEST_FRONT_END -c -o "$out/front-end.o" tests/glsl-webgl-host-test.c ||
	{ echo "glsl-webgl-host-test: FAIL (build)"; exit 1; }
${CC:-cc} -std=c11 $sanitize -Wall -Wextra -Werror -I. -o "$out/test" \
    tests/glsl-webgl-host-test.c userland/desktop/libglesv2/glsl/*.c "$out/front-end.o" -lm -pthread ||
	{ echo "glsl-webgl-host-test: FAIL (build)"; exit 1; }
# A new directory each run, so that only this run's modules are checked.
directory=$(mktemp -d "$out/modules.XXXXXX") || exit 1
status=0
ASAN_OPTIONS=detect_leaks=1 timeout 600 "$out/test" "$directory" || status=1

# Every module written is valid SPIR-V for Vulkan 1.0.
modules=0
if command -v spirv-val > /dev/null; then
	for module in "$directory"/*.spv; do
		spirv-val --target-env vulkan1.0 "$module" || { echo "FAIL spirv-val $module"; status=1; }
		modules=$((modules + 1))
	done
	echo "$modules modules checked by spirv-val"
else
	echo "spirv-val is not on this host: the modules are not checked"
	modules=1
fi

# The shaders of long loops drawn: the libraries, the program against them, lavapipe.
case $out in
/*) lib=$out/linux ;;
*) lib=$PWD/$out/linux ;;
esac
libraries_sanitize=${SANITIZE:-}
flags=
if [ -n "$libraries_sanitize" ]; then
	flags="-fsanitize=$libraries_sanitize -fno-omit-frame-pointer"
fi
make -j3 -f apps/browser/linux/Makefile gles-host MIKUSCAPE_LINUX_BUILD="$lib" \
	MIKUSCAPE_LINUX_SANITIZE="$libraries_sanitize" > "$out/build.log" 2>&1 ||
	{ tail -20 "$out/build.log"; echo "glsl-webgl-host-test: FAIL (libraries)"; exit 1; }
# The flags of the sanitizers are split into words on purpose.
# shellcheck disable=SC2086
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -DWEBGL_TEST_RUN -O1 -g -Wall -Wextra -Werror $flags -I"$lib/include" \
	-Iapps/keiland/include tests/glsl-webgl-host-test.c -o "$out/run" -L"$lib/lib" -Wl,-rpath,"$lib/lib" \
	-Wl,-rpath-link,"$lib/lib" -l:libzed-gles.so -l:libzed-egl.so -l:libvulkan.so.1 -lpthread ||
	{ echo "glsl-webgl-host-test: FAIL (build)"; exit 1; }
# A sanitizer cannot run a library the Vulkan loader of Linux's build opens with RTLD_DEEPBIND.
if [ -n "$libraries_sanitize" ]; then
	KEILAND_VULKAN_NO_DEEPBIND=1
	export KEILAND_VULKAN_NO_DEEPBIND
fi
VK_DRIVER_FILES=${VK_DRIVER_FILES:-/usr/share/vulkan/icd.d/lvp_icd.json}
export VK_DRIVER_FILES
if [ -f /usr/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json ]; then
	VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
	export VK_INSTANCE_LAYERS
fi
timeout 600 "$out/run" > "$out/run.log" 2>&1 || status=1
cat "$out/run.log"
if grep -qE 'ERROR: AddressSanitizer|runtime error:|Validation (Error|Warning)|VUID-|UNASSIGNED-' "$out/run.log"; then
	echo "glsl-webgl-host-test: a sanitizer or the validation layer reported a problem"
	status=1
fi
if [ "$modules" -gt 0 ] && [ "$status" -eq 0 ]; then
	echo "glsl-webgl-host-test: PASS"
else
	echo "glsl-webgl-host-test: FAIL"
	exit 1
fi
