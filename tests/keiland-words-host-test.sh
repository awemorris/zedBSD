#!/bin/sh
# Builds and runs tests/keiland-words-host-test.c against libkeiland's file
# chooser, media picker and selection bar (model and view), its widgets,
# drawing and input, under ASan and UBSan, with the catalogs of
# userland/desktop/locale.
#
#   sh tests/keiland-words-host-test.sh [OUTDIR]
#
# The last line is `keiland-words-host-test: PASS` or `FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/keiland-words-host-test}
CC=${CC:-cc}

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" "$OUT/obj" || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2
for name in crypto ssl png zlib webp jpeglib.h gif_lib.h; do
	ln -sfn "$ROOT/include/libc/$name" "$OUT/inc/$name" || exit 2
done

cd "$ROOT" || exit 2
U=userland/desktop
K=$U/libkeiland/ui
L=$U/libkeiland
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"

build_failed() {
	echo "keiland-words-host-test: FAIL (build)"
	exit 2
}

compile() {
	prefix=$1
	flags=$2
	shift 2
	for src in "$@"; do
		obj="$OUT/obj/$prefix-$(basename "$src" .c).o"
		timeout 120 "$CC" $flags $SAN -c "$src" -o "$obj" || build_failed
		OBJECTS="$OBJECTS $obj"
	done
}

OBJECTS=""
UI_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-maybe-uninitialized -I$OUT/inc -I. -I$K -I$U/libtruetype"
TT_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -w -I$OUT/inc -I. -I$U/libtruetype"

compile test "$UI_FLAGS -Wdeclaration-after-statement" tests/keiland-words-host-test.c
compile ui "$UI_FLAGS" \
	"$K/chooser-model.c" "$K/chooser-view.c" "$K/picker-model.c" "$K/picker-view.c" \
	"$K/canvas.c" "$K/text.c" "$K/icons.c" "$K/icons-line.c" "$K/theme.c" \
	"$K/input.c" "$K/scroll.c" "$K/scroll-bar.c" "$K/text-touch.c" \
	"$K/text-bar.c" "$K/text-select.c" "$K/ui.c" "$K/widgets.c" \
	"$K/field.c" "$K/text-area.c" "$K/list.c" "$K/cards.c" "$K/views.c"
compile kl "$UI_FLAGS" \
	"$L/recent.c" "$L/gesture.c" "$L/motion.c" "$L/scroll.c" "$L/scroll-pad.c" "$L/translate.c" "$L/platform/thread-posix.c" \
	"$U/picture/color-glyph.c" \
	userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c userland/base/libz/checksum.c \
	"$U/libpng/read.c"
compile tt "$TT_FLAGS" "$U"/libtruetype/*.c

timeout 120 "$CC" $SAN -Wl,--wrap=kl_text_draw,--wrap=kl_text_draw_fit -o "$OUT/keiland-words-host-test" $OBJECTS -lm -lpthread || build_failed
exec timeout 300 "$OUT/keiland-words-host-test" \
	"$U/fonts/mahora/Mahora-Regular.ttf" \
	"$U/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf" \
	"$OUT" \
	"$U/locale"
