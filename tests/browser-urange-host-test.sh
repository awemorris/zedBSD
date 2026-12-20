#!/bin/sh
# Builds css/urange.c alone for the Linux host and runs
# tests/browser-urange-host-test.c against it, from the top of the tree.
# Last line: browser-urange-host-test: PASS or FAIL.
#   sh tests/browser-urange-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-urange}
mkdir -p "$out"
${CC:-cc} -std=c11 -D_GNU_SOURCE -O2 -Wall -Wextra -Werror \
    -Iuserland/desktop/libbrowser -Iapps/keiland/include -I. \
    tests/browser-urange-host-test.c userland/desktop/libbrowser/css/urange.c -o "$out/test" ||
	{ echo "browser-urange-host-test: FAIL (build)"; exit 1; }
timeout 120 "$out/test"
