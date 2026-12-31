#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds and runs the host test of the search of a path in an EFI system
# partition without the case of its names (tests/esp-path-host-test.c).  Each
# run works in a new directory under build/tmp.
#
#   sh tests/esp-path-host-test.sh

tree=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$tree/build/tmp"
out=$(mktemp -d "$tree/build/tmp/esp-path.XXXXXX") || { echo "esp-path-host-test: FAIL (mktemp)"; exit 1; }
export TMPDIR="$out"

cc -std=gnu89 -Wall -Wextra -Werror -Wdeclaration-after-statement -D_GNU_SOURCE \
	"$tree/tests/esp-path-host-test.c" "$tree/userland/base/common/esp-path.c" \
	-o "$out/test" || { echo "esp-path-host-test: FAIL (build)"; exit 1; }
timeout 60 "$out/test" "$out"
