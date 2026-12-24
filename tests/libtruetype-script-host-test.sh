#!/bin/sh
# Builds and runs tests/libtruetype-script-host-test.c (libtruetype's script.c,
# unchanged) under ASan and UBSan, from the top of the tree, and checks that
# script-table.inc is as the fonts' character maps make it (fontTools).
# Last line: PASS or FAIL.
#   sh tests/libtruetype-script-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/script}
mkdir -p "$out/inc"
ln -sfn "$PWD/include/libc/truetype" "$out/inc/truetype"
d=userland/desktop/libtruetype

${PYTHON:-/usr/bin/python3} -I $d/tools/gen-script-table.py --check || { echo "FAIL (table)"; exit 1; }

${CC:-cc} -std=c11 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$out/inc" -I. -I$d \
    $d/script.c tests/libtruetype-script-host-test.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test"
