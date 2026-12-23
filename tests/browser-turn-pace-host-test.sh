#!/bin/sh
# Builds and runs tests/browser-turn-pace-host-test.c (libbrowser's css/turn-pace.c
# unchanged) under ASan and UBSan, from the top of the tree.  Last line: PASS or FAIL.
#   sh tests/browser-turn-pace-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-turn-pace}
mkdir -p "$out"
${CC:-cc} -std=c99 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Iuserland/desktop/libbrowser \
    tests/browser-turn-pace-host-test.c \
    userland/desktop/libbrowser/css/turn-pace.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test"
