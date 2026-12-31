#!/bin/sh
# Builds and runs tests/gpu-shader-module-host-test.c for the Vulkan executors
# of the NVIDIA, AMD, GHCI, Mali, PowerVR and VideoCore drivers: the shader
# modules they make and refuse.
#
#   sh tests/gpu-shader-module-host-test.sh [WORKDIR [DRIVER...]]
#
# Nothing is removed: everything goes in WORKDIR (default a new directory
# below build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
repo=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$repo/build/tmp"
out=${1:-$(mktemp -d "$repo/build/tmp/gpu-shader-module.XXXXXX")}
if [ $# -gt 0 ]; then
	shift
fi
mkdir -p "$out"
export TMPDIR="$repo/build/tmp"
CC=${CC:-cc}
flags="-std=gnu11 -O1 -g -D_POSIX_C_SOURCE=200809L -DKERN_USER_ABI_LP64 -include time.h -Wall -Wextra -Werror \
	-Wno-unused-function -ffunction-sections -fdata-sections -Wl,--gc-sections"
drivers=${*:-nvrtx amdrdna ghci mali powervr videocore}

# Each driver on its own; all read the commands with the same codec, and the linker drops what no check reaches.
status=0
for driver in $drivers; do
	vk=$repo/src/drivers/gpu/$driver/vk
	case $driver in
	nvrtx) define=-DTEST_NVRTX; sources="$vk/vk-reply.c $vk/vk-object.c" ;;
	amdrdna) define=-DTEST_AMDRDNA; sources="$vk/vk-reply.c $vk/vk-object.c" ;;
	ghci) define=-DTEST_GHCI; sources="$vk/vk-reply.c $vk/vk-object.c" ;;
	mali) define=-DTEST_MALI; sources="$vk/vk-object.c" ;;
	powervr) define=-DTEST_POWERVR; sources="$vk/vk-object.c" ;;
	videocore) define="-DTEST_VIDEOCORE -DCONFIG_DRIVER_RPI4_GPU=1"; sources="$vk/vulkan-object.c" ;;
	*) echo "unknown driver $driver"; exit 2 ;;
	esac
	if ! timeout 300 $CC $flags $define -I"$repo/include" -I"$repo/src" -I"$repo" \
		-o "$out/$driver" "$repo/tests/gpu-shader-module-host-test.c" \
		"$repo/src/drivers/gpu/i915/vk/vk-codec.c" $sources; then
		echo "FAIL gpu-shader-module-host-test $driver (build)"
		status=1
		continue
	fi
	if timeout 60 "$out/$driver"; then
		echo "PASS gpu-shader-module-host-test $driver"
	else
		echo "FAIL gpu-shader-module-host-test $driver"
		status=1
	fi
done
exit $status
