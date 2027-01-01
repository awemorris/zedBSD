#!/bin/sh
# Builds and runs tests/amdrdna-hang-host-test.c: what a run that
# does not end costs the session that put it on the ring, and the others.
#
#   sh tests/amdrdna-hang-host-test.sh [WORKDIR]
#
# Nothing is removed: everything goes in WORKDIR (default a new directory
# below build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
repo=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$repo/build/tmp"
out=${1:-$(mktemp -d "$repo/build/tmp/amdrdna-hang.XXXXXX")}
mkdir -p "$out"
export TMPDIR="$repo/build/tmp"
CC=${CC:-cc}
# The test includes space.c; what no check reaches stays without the rest of the driver.
timeout 300 $CC -std=gnu11 -O1 -g -DKERN_USER_ABI_LP64 -DHAL_ARCH_AMD64 -Wall -Wextra -Werror \
	-Wno-unused-function -ffunction-sections -fdata-sections -Wl,--gc-sections \
	-Wl,--unresolved-symbols=ignore-all -no-pie \
	-I"$repo/include" -I"$repo/src" -I"$repo" -o "$out/hang" \
	"$repo/tests/amdrdna-hang-host-test.c" "$repo/src/drivers/gpu/amdrdna/context-pool.c" \
	"$repo/src/drivers/gpu/amdrdna/command-format.c" "$repo/src/drivers/gpu/amdrdna/vm-format.c"
timeout 60 "$out/hang"
