#!/bin/sh
# Builds tests/browser-shell-scroll-ask-host-test.c with the browser shell's
# render.c against libkeiland of the Linux build
# (apps/browser/linux/Makefile), with ASan and UBSan, and runs it, from the
# top of the tree.
# Last line: browser-shell-scroll-ask-host-test: PASS or FAIL.
#   sh tests/browser-shell-scroll-ask-host-test.sh [BUILD_DIR [LINUX_BUILD_DIR]]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-shell-scroll-ask-host-test
out=${1:-build/tmp/browser-shell-scroll-ask}
linux=${2:-build/browser-linux}
[ -f "$linux/lib/libkeiland.so" ] || { echo "$name: FAIL (no $linux/lib/libkeiland.so: build apps/browser/linux first)"; exit 1; }
mkdir -p "$out"
lib=$(cd "$linux/lib" && pwd)
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -Iapps/keiland/include -I"$linux/include" -Iuserland/desktop/browser \
    tests/browser-shell-scroll-ask-host-test.c userland/desktop/browser/shell/render.c \
    -L"$lib" -lkeiland -Wl,-rpath,"$lib" -Wl,-rpath-link,"$lib" -lm -no-pie -Wl,--unresolved-symbols=ignore-all -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=0 timeout 60 "$out/test"
