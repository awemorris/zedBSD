#!/bin/sh
# Builds tests/browser-history-host-test.c with the browser shell's history.c,
# with ASan and UBSan, and runs it, from the top of the tree.
# Last line: browser-history-host-test: PASS or FAIL.
#   sh tests/browser-history-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-history-host-test
out=${1:-build/tmp/browser-history}
mkdir -p "$out"
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Iuserland/desktop/browser \
    tests/browser-history-host-test.c userland/desktop/browser/shell/history.c -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=1 timeout 120 "$out/test"
