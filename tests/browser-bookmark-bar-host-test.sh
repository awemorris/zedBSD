#!/bin/sh
# Builds tests/browser-bookmark-bar-host-test.c with the browser shell's
# bookmark-bar.c, bookmark.c and history.c against libkeiland of the Linux
# build (apps/browser/linux/Makefile), with ASan and UBSan, and runs it,
# from the top of the tree.  Pictures of the bar are written into BUILD_DIR.
# Last line: browser-bookmark-bar-host-test: PASS or FAIL.
#   sh tests/browser-bookmark-bar-host-test.sh [BUILD_DIR [LINUX_BUILD_DIR]]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-bookmark-bar-host-test
out=${1:-build/tmp/browser-bookmark-bar}
linux=${2:-build/browser-linux}
[ -f "$linux/lib/libkeiland.so" ] || { echo "$name: FAIL (no $linux/lib/libkeiland.so: build apps/browser/linux first)"; exit 1; }
mkdir -p "$out"
lib=$(cd "$linux/lib" && pwd)
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -Iapps/keiland/include -I"$linux/include" -Iuserland/desktop/browser \
    tests/browser-bookmark-bar-host-test.c userland/desktop/browser/shell/bookmark-bar.c \
    userland/desktop/browser/shell/bookmark.c userland/desktop/browser/shell/history.c \
    -L"$lib" -lkeiland -Wl,-rpath,"$lib" -Wl,-rpath-link,"$lib" -lm -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=0 timeout 60 "$out/test" "$out"
