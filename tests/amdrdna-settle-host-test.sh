#!/bin/sh
# Builds and runs tests/amdrdna-settle-host-test.c: the wait for a session's
# work before its memory is given back.
#
#   sh tests/amdrdna-settle-host-test.sh [WORKDIR]
#
# Nothing is removed: everything goes in WORKDIR (default a new directory
# below build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
repo=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$repo/build/tmp"
out=${1:-$(mktemp -d "$repo/build/tmp/amdrdna-settle.XXXXXX")}
mkdir -p "$out"
export TMPDIR="$repo/build/tmp"
CC=${CC:-cc}
# The test includes space.c; what no check reaches stays without the rest of the driver.
timeout 300 $CC -std=gnu11 -O1 -g -DKERN_USER_ABI_LP64 -DHAL_ARCH_AMD64 -Wall -Wextra -Werror \
	-Wno-unused-function -ffunction-sections -fdata-sections -Wl,--gc-sections \
	-Wl,--unresolved-symbols=ignore-all -no-pie \
	-I"$repo/include" -I"$repo/src" -I"$repo" -o "$out/settle" \
	"$repo/tests/amdrdna-settle-host-test.c" "$repo/src/drivers/gpu/amdrdna/context-pool.c"
timeout 60 "$out/settle"
