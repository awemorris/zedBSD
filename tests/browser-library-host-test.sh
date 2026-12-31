#!/bin/sh
# Builds tests/browser-library-host-test.c with the browser shell's library.c,
# history-store.c, bookmark-store.c, library-file.c, history.c, bookmark.c and bookmark-html.c against libkeiland of the Linux
# build (apps/browser/linux/Makefile), with ASan and UBSan, and runs it, from
# the top of the tree.  Each run works in a new folder of BUILD_DIR.
# Last line: browser-library-host-test: PASS or FAIL.
#   sh tests/browser-library-host-test.sh [BUILD_DIR [LINUX_BUILD_DIR]]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-library-host-test
out=${1:-build/tmp/browser-library}
linux=${2:-build/browser-linux}
[ -f "$linux/lib/libkeiland.so" ] || { echo "$name: FAIL (no $linux/lib/libkeiland.so: build apps/browser/linux first)"; exit 1; }
mkdir -p "$out"
work=$(mktemp -d "$out/run.XXXXXX") || { echo "$name: FAIL (no folder)"; exit 1; }
lib=$(cd "$linux/lib" && pwd)
shell=userland/desktop/browser/shell
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Iapps/keiland/include -I"$linux/include" -Iuserland/desktop/browser \
    tests/browser-library-host-test.c $shell/library.c $shell/history-store.c $shell/library-file.c $shell/history.c \
    $shell/bookmark-store.c $shell/bookmark.c $shell/bookmark-html.c \
    -Wl,--wrap=history_store_append \
    -L"$lib" -lkeiland -Wl,-rpath,"$lib" -Wl,-rpath-link,"$lib" -lpthread -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=1 timeout 120 "$out/test" "$work"
