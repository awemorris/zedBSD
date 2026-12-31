#!/bin/sh
# Builds and runs tests/nvrtx-sampler-host-test.c with ASan and UBSan: the
# nvrtx Vulkan executor's anisotropic filter, its sampler words.
#
#   sh tests/nvrtx-sampler-host-test.sh [WORKDIR]
#
# Nothing is removed: everything goes in WORKDIR (default a new directory
# below build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
repo=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$repo/build/tmp"
out=${1:-$(mktemp -d "$repo/build/tmp/nvrtx-sampler.XXXXXX")}
mkdir -p "$out/client-headers"
[ -e "$out/client-headers/vulkan" ] || ln -s "$repo/include/libc/vulkan" "$out/client-headers/vulkan"
export TMPDIR="$repo/build/tmp"
CC=${CC:-cc}
vk=$repo/src/drivers/gpu/nvrtx/vk
flags="-std=gnu11 -O1 -g -D_POSIX_C_SOURCE=200809L -DKERN_USER_ABI_LP64 -include time.h -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-sanitize=alignment -ffunction-sections -fdata-sections"

# The linker drops what the sampler words do not reach.
timeout 300 $CC $flags -Wl,--gc-sections \
	-I"$out/client-headers" -I"$repo/include" -I"$repo/src" -I"$repo" \
	-o "$out/test" \
	"$repo/tests/nvrtx-sampler-host-test.c" "$vk/exec-push.c"

if timeout 60 "$out/test"; then
	echo "PASS nvrtx-sampler-host-test ($out)"
else
	echo "FAIL nvrtx-sampler-host-test ($out)"
	exit 1
fi
