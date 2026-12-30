#!/bin/sh
# Builds tests/browser-bookmark-html-host-test.c with the browser shell's
# bookmark-html.c, bookmark.c, bookmark-store.c, library-file.c and history.c,
# with ASan and UBSan, and runs it, from the top of the tree.
# Each run works in a new folder of BUILD_DIR.
# Last line: browser-bookmark-html-host-test: PASS or FAIL.
#   sh tests/browser-bookmark-html-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-bookmark-html-host-test
out=${1:-build/tmp/browser-bookmark-html}
mkdir -p "$out"
work=$(mktemp -d "$out/run.XXXXXX") || { echo "$name: FAIL (no folder)"; exit 1; }
shell=userland/desktop/browser/shell
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Iuserland/desktop/browser \
    tests/browser-bookmark-html-host-test.c $shell/bookmark-html.c $shell/bookmark.c $shell/bookmark-store.c $shell/library-file.c $shell/history.c \
    -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=1 timeout 600 "$out/test" "$work"
