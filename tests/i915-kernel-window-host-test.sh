#!/bin/sh
# Builds and runs tests/i915-kernel-window-host-test.c: where the i915 Vulkan
# executor places the kernels of pipelines in a session's kernel object.
#
#   sh tests/i915-kernel-window-host-test.sh [WORKDIR]
#
# Nothing is removed: everything goes in WORKDIR (default a new directory
# below build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
repo=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$repo/build/tmp"
out=${1:-$(mktemp -d "$repo/build/tmp/i915-kernel-window.XXXXXX")}
mkdir -p "$out"
export TMPDIR="$repo/build/tmp"
vk=$repo/src/drivers/gpu/i915/vk

# What placing a kernel does not reach (the GPU's memory, the draws) has no stand-in: the linker leaves it
# unresolved, and a call to it would end the test.
timeout 300 "${CC:-cc}" -std=gnu11 -O1 -g -D_POSIX_C_SOURCE=200809L -DKERN_USER_ABI_LP64 -include time.h \
	-Wall -Wextra -Werror -ffunction-sections -fdata-sections -no-pie -Wl,--gc-sections \
	-Wl,--unresolved-symbols=ignore-all \
	-I"$repo/include" -I"$repo/src" -I"$repo" \
	-o "$out/test" "$repo/tests/i915-kernel-window-host-test.c" \
	"$vk/vk-draw.c" "$vk/vk-state.c" "$vk/vk-batch.c"
timeout 60 "$out/test"
