#!/bin/sh
# Host test of the wallpaper's decoding (userland/desktop/picture/wallpaper.c),
# with the project's libjpeg and libpng and the address and undefined behavior
# sanitizers.  The pictures are written by tests/wallpaper-decode-fixtures.py
# (Python with PIL).
#
#   sh tests/wallpaper-decode-host-test.sh [OUTPUT]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
cd "$(dirname -- "$0")/.."
top="$(pwd -P)"
base="${1:-$top/build/tmp/wallpaper-decode-host}"
mkdir -p "$base"
out="$(mktemp -d "$base/run-XXXXXX")"
mkdir -p "$out/files" "$out/include/png" "$out/obj"
for h in "$top/include/libc/png/"*.h; do
	ln -sfn "$h" "$out/include/png/$(basename "$h")"
done
for n in jpeglib.h zlib zlib.h; do
	[ -e "$top/include/libc/$n" ] && ln -sfn "$top/include/libc/$n" "$out/include/$n"
done

/usr/bin/python3 -I tests/wallpaper-decode-fixtures.py "$out/files"

flags="-O1 -g -D_GNU_SOURCE -I$out/include -I. -fsanitize=address,undefined -fno-sanitize-recover=all"
objects=""
for file in userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c userland/base/libz/checksum.c \
	userland/desktop/libpng/read.c userland/desktop/libjpeg/*.c userland/desktop/libjpeg/parts/*.c; do
	obj="$out/obj/$(echo "$file" | tr / -).o"
	${CC:-cc} $flags -w -c "$file" -o "$obj"
	objects="$objects $obj"
done
for file in userland/desktop/picture/wallpaper.c tests/wallpaper-decode-host-test.c; do
	obj="$out/obj/$(basename "$file" .c).o"
	${CC:-cc} $flags -std=gnu11 -Wall -Wextra -Werror -c "$file" -o "$obj"
	objects="$objects $obj"
done
${CC:-cc} $flags $objects -o "$out/decode-test"

timeout 120 "$out/decode-test" "$out/files"
echo "wallpaper-decode-host-test: PASS"
