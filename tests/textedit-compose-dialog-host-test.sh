#!/bin/sh
# Builds and runs tests/textedit-compose-dialog-host-test.c (Text Editor's
# composed text when a dialog or the chooser opens, and a read-only file is
# not replaced) with the editor's and
# libkeiland's sources, under AddressSanitizer and
# UndefinedBehaviorSanitizer, from the top of the tree.
# Last line: textedit-compose-dialog: PASS or FAIL.
#
#   sh tests/textedit-compose-dialog-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
work=${1:-build/tmp/textedit-compose-dialog}
inc=$work/inc
mkdir -p "$inc/truetype" "$inc/keiland"
cp include/libc/truetype/truetype.h "$inc/truetype/"
cp include/libc/keiland/keiland*.h "$inc/keiland/"
ln -sfn "$PWD/include/libc/wayland" "$inc/wayland"
for n in crypto ssl png zlib webp jpeglib.h gif_lib.h; do ln -sfn "$PWD/include/libc/$n" "$inc/$n"; done
U=userland/desktop
D=$U/textedit
L=$U/libkeiland
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function -Wno-format-truncation \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$inc" -I"$inc/wayland" -I$L/ui -I$D -I$U/libbrowser -I. -I$U/libtruetype \
	tests/textedit-compose-dialog-host-test.c \
	$D/buffer.c $D/undo.c $D/file.c $D/encoding.c $U/libbrowser/base/encoding.c $U/libbrowser/base/encoding-table.c $U/libbrowser/base/buffer.c $U/libbrowser/base/utf.c \
	$D/layout.c $D/find.c $D/edit.c $D/app.c $D/draw.c $D/canvas.c $D/text.c \
	$L/ui/theme.c $L/ui/canvas.c $L/ui/text.c $L/ui/input.c $L/ui/scroll.c $L/ui/scroll-bar.c $L/ui/text-touch.c $L/scroll.c $L/scroll-pad.c $L/motion.c $L/gesture.c $L/translate.c \
	$U/libtruetype/*.c $U/picture/color-glyph.c userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c \
	userland/base/libz/checksum.c userland/desktop/libpng/read.c -lm -o "$work/test" ||
	{ echo "textedit-compose-dialog: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$work/test" "$work/read-only.txt" || { echo "textedit-compose-dialog: FAIL"; exit 1; }
