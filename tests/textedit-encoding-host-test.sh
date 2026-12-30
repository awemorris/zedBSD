#!/bin/sh
# Builds and runs tests/textedit-encoding-host-test.c (Text Editor's reading
# and saving of UTF-16 and the Japanese encodings) with the editor's files and
# the browser engine's encodings, under AddressSanitizer and
# UndefinedBehaviorSanitizer, from the top of the tree.
# Last line: textedit-encoding: PASS or FAIL.
#
#   sh tests/textedit-encoding-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
work=${1:-build/tmp/textedit-encoding}
inc=$work/inc
mkdir -p "$inc/truetype" "$inc/keiland"
cp include/libc/truetype/truetype.h "$inc/truetype/"
cp include/libc/keiland/keiland*.h "$inc/keiland/"
ln -sfn "$PWD/include/libc/wayland" "$inc/wayland"
for n in crypto ssl png zlib webp jpeglib.h gif_lib.h; do ln -sfn "$PWD/include/libc/$n" "$inc/$n"; done
files=$(mktemp -d "$work/files.XXXXXX") || exit 1
U=userland/desktop
D=$U/textedit
B=$U/libbrowser
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function -Wno-format-truncation \
	-ffunction-sections -Wl,--gc-sections \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$inc" -I"$inc/wayland" -I$U/libkeiland/ui -I$D -I$B -I. -I$U/libtruetype \
	tests/textedit-encoding-host-test.c \
	$D/file.c $D/encoding.c $D/buffer.c $D/text.c \
	$B/base/encoding.c $B/base/encoding-table.c $B/base/buffer.c $B/base/utf.c \
	-o "$work/test" ||
	{ echo "textedit-encoding: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=1 timeout 120 "$work/test" "$files" || { echo "textedit-encoding: FAIL"; exit 1; }
echo "textedit-encoding: PASS"
