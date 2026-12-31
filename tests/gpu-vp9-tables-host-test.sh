#!/bin/sh
# Builds and runs tests/gpu-vp9-tables-host-test.c with ASan and UBSan.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/gpu-vp9-tables-host-test}
mkdir -p "$out" || exit 1
export TMPDIR="$PWD/build/tmp"
${CC:-cc} -std=c11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Wall -Wextra -Werror -Wdeclaration-after-statement \
    -Isrc \
    tests/gpu-vp9-tables-host-test.c \
    src/drivers/gpu/video/vp9-tables.c \
    -o "$out/test" || { echo "gpu-vp9-tables-host-test: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=1 timeout 60 "$out/test"
