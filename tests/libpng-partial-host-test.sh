#!/bin/sh
# Builds the tree's libpng and libz with the address and undefined behavior
# sanitizers and runs tests/libpng-partial-host-test.c (damaged PNG files).
# Last line: libpng-partial-host-test: PASS or FAIL.
#   sh tests/libpng-partial-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=libpng-partial-host-test
work=${1:-build/tmp/$name}
mkdir -p "$work/include" || exit 1
for part in png zlib; do
    ln -sfn "$PWD/include/libc/$part" "$work/include/$part" || exit 1
done
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I"$work/include" \
    userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c userland/base/libz/checksum.c userland/base/libz/deflate.c \
    userland/desktop/libpng/read.c userland/desktop/libpng/write.c "tests/$name.c" -o "$work/test" ||
    { echo "$name: FAIL (build)"; exit 1; }
timeout 120 "$work/test" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
