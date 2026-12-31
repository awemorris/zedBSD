#!/bin/sh
# Builds and runs tests/browser-touch-owner-host-test.c (the browser's touch.c
# and libkeiland's scroller, gesture and motion unchanged) under ASan and
# UBSan, from the top of the tree.  Last line: PASS or FAIL.
#   sh tests/browser-touch-owner-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-touch-owner}
mkdir -p "$out"
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Iapps/keiland/include -Iuserland/desktop/browser \
    tests/browser-touch-owner-host-test.c \
    userland/desktop/browser/shell/touch.c \
    userland/desktop/libkeiland/scroll.c \
    userland/desktop/libkeiland/scroll-pad.c \
    userland/desktop/libkeiland/gesture.c \
    userland/desktop/libkeiland/motion.c -lm -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test"
