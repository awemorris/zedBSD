#!/bin/sh
# Builds and runs tests/libtruetype-indic-host-test.c (libtruetype's indic.c,
# unchanged) under ASan and UBSan, from the top of the tree.  Last line: PASS
# or FAIL.
#   sh tests/libtruetype-indic-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/indic}
mkdir -p "$out/inc"
ln -sfn "$PWD/include/libc/truetype" "$out/inc/truetype"
d=userland/desktop/libtruetype

${CC:-cc} -std=c11 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$out/inc" -I. -I$d \
    $d/indic.c tests/libtruetype-indic-host-test.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test"
