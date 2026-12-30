#!/bin/sh
# Builds tests/browser-history-store-host-test.c with the browser shell's
# history-store.c, library-file.c and history.c, with ASan and UBSan, and runs
# it, from the top of the tree.
# Each run works in a new folder of BUILD_DIR.
# Last line: browser-history-store-host-test: PASS or FAIL.
#   sh tests/browser-history-store-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-history-store-host-test
out=${1:-build/tmp/browser-history-store}
mkdir -p "$out"
work=$(mktemp -d "$out/run.XXXXXX") || { echo "$name: FAIL (no folder)"; exit 1; }
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Iuserland/desktop/browser \
    tests/browser-history-store-host-test.c userland/desktop/browser/shell/library-file.c \
    userland/desktop/browser/shell/history-store.c userland/desktop/browser/shell/history.c -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=1 timeout 120 "$out/test" "$work"
