#!/bin/sh
# Builds and runs tests/keiland-keymap-field-host-test.c (libkeiland's field,
# text area and button with the keys of a window that has the compositor's
# keymap) with libkeiland's sources, under AddressSanitizer and
# UndefinedBehaviorSanitizer, from the top of the tree.  Last line: PASS or
# FAIL.
#
#   sh tests/keiland-keymap-field-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
work=${1:-build/tmp/keiland-keymap-field}
inc=$work/inc
mkdir -p "$inc/truetype" "$inc/keiland"
cp include/libc/truetype/truetype.h "$inc/truetype/"
cp include/libc/keiland/keiland*.h "$inc/keiland/"
ln -sfn "$PWD/include/libc/wayland" "$inc/wayland"
for n in crypto ssl png zlib webp jpeglib.h gif_lib.h; do ln -sfn "$PWD/include/libc/$n" "$inc/$n"; done
U=userland/desktop
L=$U/libkeiland
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -Wno-format-truncation \
	-fsanitize=address,undefined -fno-sanitize-recover=all -ffunction-sections -fdata-sections -Wl,--gc-sections \
	-I"$inc" -I"$inc/wayland" -I$L/ui -I. -I$U/libtruetype \
	tests/keiland-keymap-field-host-test.c \
	$L/ui/ui.c $L/ui/field.c $L/ui/text-area.c $L/ui/text-input.c $L/ui/widgets.c $L/ui/icons.c $L/ui/icons-line.c \
	$L/ui/chrome-none.c $L/input-mode.c $L/ui/edit.c $L/ui/canvas.c $L/ui/text.c \
	$L/ui/theme.c $L/ui/input.c $L/ui/scroll.c $L/ui/scroll-bar.c $L/ui/text-touch.c $L/ui/text-bar.c $L/ui/text-select.c \
	$L/gesture.c $L/motion.c $L/scroll.c $L/scroll-pad.c $L/translate.c \
	$U/libtruetype/*.c $U/picture/color-glyph.c userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c \
	userland/base/libz/checksum.c userland/desktop/libpng/read.c -lm -o "$work/test" ||
	{ echo "keiland-keymap-field: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$work/test" || { echo "keiland-keymap-field: FAIL"; exit 1; }
