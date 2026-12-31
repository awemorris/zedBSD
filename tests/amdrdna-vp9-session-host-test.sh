#!/bin/sh
# Builds and runs tests/amdrdna-vp9-session-host-test.c with ASan and UBSan:
# the amdrdna Vulkan executor's VP9 decode, driven by the commands libvulkan
# writes, on a fake node and video engine.
#
#   sh tests/amdrdna-vp9-session-host-test.sh [WORKDIR]
#
# Nothing is removed: everything goes in WORKDIR (default a new directory
# below build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
repo=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$repo/build/tmp"
out=${1:-$(mktemp -d "$repo/build/tmp/amdrdna-vp9-session.XXXXXX")}
mkdir -p "$out/client-headers"
[ -e "$out/client-headers/vulkan" ] || ln -s "$repo/include/libc/vulkan" "$out/client-headers/vulkan"
export TMPDIR="$repo/build/tmp"
CC=${CC:-cc}
vk=$repo/src/drivers/gpu/amdrdna/vk
compiler=$repo/src/drivers/gpu/amdrdna/compiler
flags="-std=gnu11 -O1 -g -D_POSIX_C_SOURCE=200809L -DKERN_USER_ABI_LP64 -include time.h -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-sanitize=alignment -ffunction-sections -fdata-sections"

# The two codecs share a file name: libvulkan's goes through a copy of its own name.
cp "$repo/userland/desktop/libvulkan/codec.c" "$out/client-codec.c"

# libvulkan's video encoders, apart from the executor's side.
timeout 300 $CC $flags -Wno-unused-function -I"$out/client-headers" -I"$repo/include" -I"$repo/src" -I"$repo" \
	-c -o "$out/wire.o" "$repo/tests/amdrdna-vp9-session-wire.c"

timeout 600 $CC $flags -Wl,--gc-sections \
	-I"$out/client-headers" -I"$repo/include" -I"$repo/src" -I"$repo" -I"$repo/userland/desktop/libvulkan" \
	-o "$out/test" \
	"$repo/tests/amdrdna-vp9-session-host-test.c" \
	"$vk/vk-object.c" "$vk/vk-session.c" "$vk/vk-stream.c" "$vk/vk-dispatch.c" "$vk/vk-device.c" \
	"$vk/vk-reply.c" "$vk/vk-memory.c" "$vk/vk-resource.c" "$vk/vk-layout.c" "$vk/vk-target.c" "$vk/vk-pipeline.c" \
	"$vk/vk-command.c" "$vk/vk-record.c" "$vk/vk-execute.c" "$vk/vk-queue.c" "$vk/vk-pm4.c" "$vk/vk-state.c" \
	"$vk/vk-descriptor.c" "$vk/vk-quad.c" "$vk/vk-float.c" "$repo/src/drivers/gpu/amdrdna/command-format.c" \
	"$compiler/gfx10-compile.c" "$compiler/gfx10-wait.c" "$compiler/gfx10-encode.c" "$compiler/gfx10-program.c" \
	"$repo/src/drivers/gpu/compiler/spirv.c" "$repo/src/drivers/gpu/compiler/optimize.c" \
	"$repo/src/drivers/gpu/i915/vk/vk-codec.c" "$repo/userland/desktop/libvulkan/wire.c" "$out/client-codec.c" "$out/wire.o" \
	"$repo/src/drivers/gpu/amdrdna/vcn-format.c" \
	"$repo/src/drivers/gpu/video/vp9-picture.c" "$repo/src/drivers/gpu/video/vp9-tables.c" -lm

if ASAN_OPTIONS=detect_leaks=1 timeout 300 "$out/test"; then
	echo "PASS amdrdna-vp9-session-host-test ($out)"
else
	echo "FAIL amdrdna-vp9-session-host-test ($out)"
	exit 1
fi
