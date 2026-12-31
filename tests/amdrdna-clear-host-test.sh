#!/bin/sh
# Builds and runs tests/amdrdna-clear-host-test.c with ASan and UBSan: the
# amdrdna Vulkan executor's clears of colour images, filled or drawn.
#
#   sh tests/amdrdna-clear-host-test.sh [WORKDIR]
#
# Nothing is removed: everything goes in WORKDIR (default a new directory
# below build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
repo=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$repo/build/tmp"
out=${1:-$(mktemp -d "$repo/build/tmp/amdrdna-clear.XXXXXX")}
mkdir -p "$out"
export TMPDIR="$repo/build/tmp"
CC=${CC:-cc}
vk=$repo/src/drivers/gpu/amdrdna/vk
flags="-std=gnu11 -O1 -g -D_POSIX_C_SOURCE=200809L -DKERN_USER_ABI_LP64 -include time.h -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-sanitize=alignment -ffunction-sections -fdata-sections"

# The test includes vk-execute.c; the linker drops what no check reaches, and the fills are the test's to record.
timeout 300 $CC $flags -Wno-unused-function -Wl,--gc-sections -Wl,--wrap=amdrdna_vk_pm4_fill \
	-I"$repo/include" -I"$repo/src" -I"$repo" \
	-o "$out/test" \
	"$repo/tests/amdrdna-clear-host-test.c" \
	"$vk/vk-pm4.c" "$vk/vk-state.c" "$vk/vk-resource.c" "$vk/vk-memory.c" "$vk/vk-descriptor.c" "$vk/vk-float.c" \
	"$repo/src/drivers/gpu/amdrdna/command-format.c" "$repo/src/drivers/gpu/amdrdna/compiler/gfx10-program.c"

if timeout 60 "$out/test"; then
	echo "PASS amdrdna-clear-host-test ($out)"
else
	echo "FAIL amdrdna-clear-host-test ($out)"
	exit 1
fi
