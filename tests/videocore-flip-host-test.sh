#!/bin/sh
# Builds and runs tests/videocore-flip-host-test.c with each generation's
# planes: the Raspberry Pi 4's display-flip.c and the Pi 5's hvs6-flip.c.
#
#   sh tests/videocore-flip-host-test.sh [WORKDIR]
#
# Nothing is removed: everything goes in WORKDIR (default a new directory
# below build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
repo=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$repo/build/tmp"
out=${1:-$(mktemp -d "$repo/build/tmp/videocore-flip.XXXXXX")}
mkdir -p "$out"
export TMPDIR="$repo/build/tmp"
CC=${CC:-cc}
# The test includes the driver's file; what no check reaches stays without the rest of the driver.
build() {
	timeout 300 $CC -std=gnu11 -O1 -g -DKERN_USER_ABI_LP64 -Wall -Wextra -Werror \
		-Wno-unused-function -ffunction-sections -fdata-sections -Wl,--gc-sections \
		-Wl,--unresolved-symbols=ignore-all -no-pie "$@" \
		-I"$repo/include" -I"$repo/src" -I"$repo" "$repo/tests/videocore-flip-host-test.c"
}
build -o "$out/flip-hvs5"
build -DTEST_HVS6 -o "$out/flip-hvs6"
timeout 60 "$out/flip-hvs5"
timeout 60 "$out/flip-hvs6"
