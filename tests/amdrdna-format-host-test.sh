#!/bin/sh
# Builds and runs tests/amdrdna-format-host-test.c with ASan and UBSan: the
# formats the amdrdna Vulkan executor samples, the images made of them and
# their descriptors.
#
#   sh tests/amdrdna-format-host-test.sh [WORKDIR]
#
# Nothing is removed: everything goes in WORKDIR (default a new directory
# below build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
repo=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$repo/build/tmp"
out=${1:-$(mktemp -d "$repo/build/tmp/amdrdna-format.XXXXXX")}
mkdir -p "$out"
export TMPDIR="$repo/build/tmp"
CC=${CC:-cc}
vk=$repo/src/drivers/gpu/amdrdna/vk
flags="-std=gnu11 -O1 -g -D_POSIX_C_SOURCE=200809L -DKERN_USER_ABI_LP64 -include time.h -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-sanitize=alignment -ffunction-sections -fdata-sections"

# The two halves include vk-device.c and vk-resource.c; the linker drops what no check reaches.
timeout 300 $CC $flags -Wno-unused-function -Wl,--gc-sections \
	-I"$repo/include" -I"$repo/src" -I"$repo" \
	-o "$out/test" \
	"$repo/tests/amdrdna-format-host-test.c" "$repo/tests/amdrdna-format-image.c" \
	"$vk/vk-descriptor.c" "$vk/vk-state.c" "$vk/vk-float.c"

if timeout 60 "$out/test"; then
	echo "PASS amdrdna-format-host-test ($out)"
else
	echo "FAIL amdrdna-format-host-test ($out)"
	exit 1
fi
