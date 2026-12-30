#!/bin/sh
# Host test of the EXIF orientation's reading of short blocks
# (userland/desktop/picture/picture.c), with the project's libjpeg and libgif and the
# address and undefined behavior sanitizers.
#
#   sh tests/picture-exif-host-test.sh [OUTPUT]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
cd "$(dirname -- "$0")/.."
top="$(pwd -P)"
base="${1:-$top/build/tmp/picture-exif-host}"
mkdir -p "$base"
out="$(mktemp -d "$base/run-XXXXXX")"
mkdir -p "$out/include" "$out/obj"
ln -sfn "$top/include/libc/jpeglib.h" "$out/include/jpeglib.h"
ln -sfn "$top/include/libc/gif_lib.h" "$out/include/gif_lib.h"

flags="-O1 -g -D_GNU_SOURCE -I$out/include -I. -fsanitize=address,undefined -fno-sanitize-recover=all"
objects=""
for file in userland/desktop/libjpeg/*.c userland/desktop/libjpeg/parts/*.c userland/desktop/libgif/*.c; do
	obj="$out/obj/$(echo "$file" | tr / -).o"
	${CC:-cc} $flags -w -c "$file" -o "$obj"
	objects="$objects $obj"
done
${CC:-cc} $flags -std=gnu11 -Wall -Wextra -Werror userland/desktop/picture/picture.c tests/picture-exif-host-test.c $objects -o "$out/exif-test"

timeout 60 "$out/exif-test"
