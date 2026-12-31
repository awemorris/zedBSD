#!/bin/sh
# Builds and runs tests/imageview-transparent-host-test.c from the top of the tree
# (libpng, libjpeg and libgif of the tree).
#   sh tests/imageview-transparent-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out="${1:-$(pwd -P)/build/tmp/imageview-transparent}"
mkdir -p "$out/include" || exit 2
for name in png zlib gif_lib.h jpeglib.h jconfig.h jmorecfg.h jerror.h; do
	[ ! -e "include/libc/$name" ] || ln -sfn "$(pwd -P)/include/libc/$name" "$out/include/$name"
done
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-format-truncation \
    -I. -I"$out/include" \
    tests/imageview-transparent-host-test.c \
    userland/desktop/imageview/image.c \
    userland/desktop/picture/picture.c \
    userland/desktop/picture/png-write.c \
    userland/desktop/libpng/*.c userland/desktop/libjpeg/*.c userland/desktop/libjpeg/parts/*.c userland/desktop/libgif/*.c \
    userland/base/libz/*.c -lm -o "$out/test" ||
	{ echo "FAIL (build)"; exit 2; }
timeout 60 "$out/test" "$out"
