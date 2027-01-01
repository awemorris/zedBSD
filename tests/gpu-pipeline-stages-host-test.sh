#!/bin/sh
# Builds and runs tests/gpu-pipeline-stages-host-test.c for the i915, xe and
# nvrtx drivers: the shader stages a graphics pipeline may leave out.
#
#   sh tests/gpu-pipeline-stages-host-test.sh [WORKDIR]
#
# Nothing is removed: everything goes in WORKDIR (default a new directory
# below build/tmp).  Needs glslc.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
repo=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$repo/build/tmp"
out=${1:-$(mktemp -d "$repo/build/tmp/gpu-pipeline-stages.XXXXXX")}
mkdir -p "$out"
export TMPDIR="$repo/build/tmp"
CC=${CC:-cc}
gpu=$repo/src/drivers/gpu
flags="-std=gnu11 -O0 -g -D_POSIX_C_SOURCE=200809L -DKERN_USER_ABI_LP64 -DHAL_ARCH_AMD64 -include time.h -Wall -Wextra -Werror \
	-Wno-unused-function -ffunction-sections -fdata-sections -Wl,--gc-sections"

# The two shaders.
for shader in store.vert empty.frag; do
	glslc --target-env=vulkan1.0 -o "$out/$shader.spv" "$repo/tests/gpu-pipeline-stages/$shader"
done

# Each driver on its own, with its compiler; the linker drops what no pipeline reaches.
status=0
for driver in i915 xe nvrtx; do
	case $driver in
	i915) define=-DTEST_I915; sources="$gpu/i915/compiler/eu.c $gpu/i915/compiler/compile.c" ;;
	xe) define=-DTEST_XE; sources="$gpu/xe/compiler/eu.c $gpu/xe/compiler/compile.c $gpu/xe/vk/vk-gen.c" ;;
	nvrtx) define=-DTEST_NVRTX; sources=$(ls "$gpu"/nvrtx/compiler/sm75/*.c) ;;
	esac
	if ! timeout 300 $CC $flags $define -I"$repo/include" -I"$repo/src" -I"$repo" \
		-o "$out/$driver" "$repo/tests/gpu-pipeline-stages-host-test.c" \
		"$gpu/compiler/spirv.c" "$gpu/compiler/optimize.c" "$gpu/compiler/skip.c" "$gpu/i915/vk/vk-codec.c" $sources -lm; then
		echo "FAIL gpu-pipeline-stages-host-test $driver (build)"
		status=1
		continue
	fi
	if timeout 60 "$out/$driver" "$out/store.vert.spv" "$out/empty.frag.spv"; then
		echo "PASS gpu-pipeline-stages-host-test $driver"
	else
		echo "FAIL gpu-pipeline-stages-host-test $driver"
		status=1
	fi
done
exit $status
