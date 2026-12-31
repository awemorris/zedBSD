#!/bin/sh
# Builds and runs tests/amdrdna-mip-host-test.c with ASan and UBSan: the
# amdrdna Vulkan executor's mip chains, the image descriptor of a view's
# levels and the levels of detail a sampler keeps.
#
#   sh tests/amdrdna-mip-host-test.sh [WORKDIR]
#
# Nothing is removed: everything goes in WORKDIR (default a new directory
# below build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
repo=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$repo/build/tmp"
out=${1:-$(mktemp -d "$repo/build/tmp/amdrdna-mip.XXXXXX")}
mkdir -p "$out"
export TMPDIR="$repo/build/tmp"
CC=${CC:-cc}
vk=$repo/src/drivers/gpu/amdrdna/vk
flags="-std=gnu11 -O1 -g -D_POSIX_C_SOURCE=200809L -DKERN_USER_ABI_LP64 -include time.h -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-sanitize=alignment -ffunction-sections -fdata-sections"

# The test includes vk-resource.c; the linker drops what no check reaches.
timeout 300 $CC $flags -Wno-unused-function -Wl,--gc-sections \
	-I"$repo/include" -I"$repo/src" -I"$repo" \
	-o "$out/test" \
	"$repo/tests/amdrdna-mip-host-test.c" \
	"$vk/vk-descriptor.c" "$vk/vk-memory.c" "$vk/vk-float.c" "$vk/vk-state.c" \
	"$repo/src/drivers/gpu/i915/vk/vk-codec.c"

if timeout 60 "$out/test"; then
	echo "PASS amdrdna-mip-host-test ($out)"
else
	echo "FAIL amdrdna-mip-host-test ($out)"
	exit 1
fi
