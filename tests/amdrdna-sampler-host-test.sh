#!/bin/sh
# Builds and runs tests/amdrdna-sampler-host-test.c with ASan and UBSan: the
# amdrdna Vulkan executor's anisotropic filter, its sampler words and what
# the device reports.
#
#   sh tests/amdrdna-sampler-host-test.sh [WORKDIR]
#
# Nothing is removed: everything goes in WORKDIR (default a new directory
# below build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
repo=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$repo/build/tmp"
out=${1:-$(mktemp -d "$repo/build/tmp/amdrdna-sampler.XXXXXX")}
mkdir -p "$out"
export TMPDIR="$repo/build/tmp"
CC=${CC:-cc}
vk=$repo/src/drivers/gpu/amdrdna/vk
flags="-std=gnu11 -O1 -g -D_POSIX_C_SOURCE=200809L -DKERN_USER_ABI_LP64 -include time.h -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-sanitize=alignment -ffunction-sections -fdata-sections"

# The test includes vk-device.c; the linker drops what no check reaches.
timeout 300 $CC $flags -Wno-unused-function -Wl,--gc-sections \
	-I"$repo/include" -I"$repo/src" -I"$repo" \
	-o "$out/test" \
	"$repo/tests/amdrdna-sampler-host-test.c" \
	"$vk/vk-descriptor.c" "$vk/vk-state.c" "$vk/vk-float.c"

if timeout 60 "$out/test"; then
	echo "PASS amdrdna-sampler-host-test ($out)"
else
	echo "FAIL amdrdna-sampler-host-test ($out)"
	exit 1
fi
