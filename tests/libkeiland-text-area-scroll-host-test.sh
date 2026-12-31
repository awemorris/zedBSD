#!/bin/sh
# Builds and runs tests/libkeiland-text-area-scroll-host-test.c (how a text
# area of several lines scrolls with a finger, the wheel and its program)
# under ASan and UBSan, from the top of the tree.
# Last line: libkeiland-text-area-scroll-host-test: PASS or FAIL.
#
#   sh tests/libkeiland-text-area-scroll-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
name=libkeiland-text-area-scroll-host-test
work=${1:-build/tmp/libkeiland-text-area-scroll}
inc=$work/inc
mkdir -p "$inc/truetype" "$inc/keiland" || { echo "$name: FAIL (mkdir)"; exit 1; }
cp include/libc/truetype/truetype.h "$inc/truetype/"
cp include/libc/keiland/keiland*.h "$inc/keiland/"
ln -sfn "$PWD/include/libc/wayland" "$inc/wayland"
for n in crypto ssl png zlib webp jpeglib.h gif_lib.h; do ln -sfn "$PWD/include/libc/$n" "$inc/$n"; done
U=userland/desktop
L=$U/libkeiland
# (Symbols of the libraries that are not linked are never reached by the cases.)
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -Wno-format-truncation -ffunction-sections \
	-fsanitize=address,undefined -fno-sanitize-recover=all -no-pie -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
	-I"$inc" -I"$inc/wayland" -I$L -I$L/ui -I. -I$U/libtruetype \
	"tests/$name.c" \
	$L/ui/ui.c $L/ui/text-area.c $L/ui/edit.c $L/ui/canvas.c $L/ui/text.c $L/ui/theme.c $L/ui/input.c \
	$L/ui/scroll.c $L/ui/scroll-bar.c $L/ui/text-touch.c $L/ui/text-bar.c $L/ui/text-select.c \
	$L/gesture.c $L/motion.c $L/scroll.c $L/scroll-pad.c $L/translate.c \
	$U/libtruetype/*.c $U/picture/color-glyph.c userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c \
	userland/base/libz/checksum.c userland/desktop/libpng/read.c -lm -o "$work/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$work/test" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
