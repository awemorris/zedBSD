#!/bin/sh
# Builds layout/pin.c alone for the Linux host and runs
# tests/browser-layout-pin-host-test.c against it, from the top of the tree.
# Last line: PASS or FAIL.
#   sh tests/browser-layout-pin-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-layout-pin}
mkdir -p "$out"
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Iuserland/desktop/libbrowser -Iuserland/desktop/include -I. \
    tests/browser-layout-pin-host-test.c userland/desktop/libbrowser/layout/pin.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 120 "$out/test"
