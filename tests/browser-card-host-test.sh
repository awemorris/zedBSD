#!/bin/sh
# Builds tests/browser-card-host-test.c with the browser shell's prompt.c,
# unresponsive.c, about.c and touch.c against libkeiland of the Linux build
# (apps/browser/linux/Makefile) and runs it, from the top of the tree.
# Last line: PASS or FAIL.
#   sh tests/browser-card-host-test.sh [BUILD_DIR [LINUX_BUILD_DIR]]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-card}
linux=${2:-build/browser-linux}
[ -f "$linux/lib/libkeiland.so" ] || { echo "FAIL (no $linux/lib/libkeiland.so: build apps/browser/linux first)"; exit 1; }
mkdir -p "$out"
lib=$(cd "$linux/lib" && pwd)
shell=userland/desktop/browser/shell
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -Iapps/keiland/include -I. -Iuserland/desktop/browser tests/browser-card-host-test.c \
    "$shell/prompt.c" "$shell/unresponsive.c" "$shell/about.c" "$shell/touch.c" \
    -L"$lib" -lkeiland -Wl,-rpath,"$lib" -Wl,-rpath-link,"$lib" -lm -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=0 timeout 60 "$out/test" "$linux/share/fonts/keiland.ttf"
