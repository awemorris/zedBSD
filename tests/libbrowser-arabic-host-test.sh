#!/bin/sh
# Builds and runs tests/libbrowser-arabic-host-test.c (libbrowser's
# text/arabic.c and arabic-table.c, unchanged) under ASan and UBSan, from the
# top of the tree.  Last line: PASS or FAIL.
#   sh tests/libbrowser-arabic-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/arabic}
mkdir -p "$out/inc" || { echo "FAIL (build)"; exit 1; }
ln -sfn "$PWD/include/libc/truetype" "$out/inc/truetype"
d=userland/desktop/libbrowser

${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$out/inc" -I. -I$d \
    $d/text/arabic.c $d/text/arabic-table.c tests/libbrowser-arabic-host-test.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test"
