#!/bin/sh
# Builds and runs tests/nvrtx-copy-pitch-host-test.c with ASan and UBSan: the
# nvrtx Vulkan executor's copies of long buffer rows over a model of the GPU.
#
#   sh tests/nvrtx-copy-pitch-host-test.sh [WORKDIR]
#
# Nothing is removed: everything goes in WORKDIR (default a new directory
# below build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
repo=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$repo/build/tmp"
out=${1:-$(mktemp -d "$repo/build/tmp/nvrtx-copy-pitch.XXXXXX")}
mkdir -p "$out/client-headers"
[ -e "$out/client-headers/vulkan" ] || ln -s "$repo/include/libc/vulkan" "$out/client-headers/vulkan"
export TMPDIR="$repo/build/tmp"
CC=${CC:-cc}
src=$repo/src/drivers/gpu/nvrtx
flags="-std=gnu11 -O1 -g -D_GNU_SOURCE -DKERN_USER_ABI_LP64 -include time.h -Wall -Wextra -Werror -Wno-maybe-uninitialized \
	-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-sanitize=alignment -ffunction-sections -fdata-sections"

# The linker drops what the copies do not reach.
timeout 300 $CC $flags -Wl,--gc-sections \
	-I"$out/client-headers" -I"$repo/include" -I"$repo/src" -I"$repo" \
	-o "$out/test" \
	"$repo/tests/nvrtx-copy-pitch-host-test.c" \
	"$src/vk/vk-execute.c" "$src/vk/vk-resource.c" "$src/vk/vk-memory.c" "$src/vk/vk-object.c" \
	"$src/vk/vk-reply.c" "$src/vk/vk-layout.c" "$src/vk/vk-target.c" "$src/vk/vk-pipeline.c" \
	"$src/vk/exec-push.c" "$src/vk/exec-copy.c" "$src/draw-push.c" "$src/compute-launch.c" "$src/wire.c" \
	"$src/compiler/sm75"/*.c "$repo/src/drivers/gpu/compiler/spirv.c" \
	"$repo/src/drivers/gpu/compiler/optimize.c" "$repo/src/drivers/gpu/i915/vk/vk-codec.c" -lm

if timeout 120 "$out/test"; then
	echo "PASS nvrtx-copy-pitch-host-test ($out)"
else
	echo "FAIL nvrtx-copy-pitch-host-test ($out)"
	exit 1
fi
