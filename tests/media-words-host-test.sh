#!/bin/sh
# Builds and runs tests/media-words-host-test.c against Music's and
# Photos' views with userland/desktop/panes and libkeiland under ASan and
# UBSan, with the Japanese catalogs of userland/desktop/locale.
#
#   sh tests/media-words-host-test.sh [OUTDIR]
#
# The last line is `media-words-host-test: PASS` or FAIL; exits 2 if it cannot
# build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/media-words-host-test}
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

compile() {
	prefix=$1
	flags=$2
	shift 2
	for src in "$@"; do
		obj="$OUT/obj/$prefix-$(basename "$src" .c).o"
		timeout 120 "$CC" $flags $SAN -c "$src" -o "$obj" || exit 2
		OBJECTS="$OBJECTS $obj"
	done
}

OBJECTS=""
STRICT="-std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror -Wdeclaration-after-statement -I$OUT/inc -I. -I$L"
UI_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-maybe-uninitialized -I$OUT/inc -I. -I$K -I$L -I$U/libtruetype"
TT_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -w -I$OUT/inc -I. -I$U/libtruetype"

compile pn "$STRICT" "$U/panes/panes.c"
compile ui "$UI_FLAGS" \
	"$K/canvas.c" "$K/text.c" "$K/icons.c" "$K/icons-line.c" "$K/theme.c" \
	"$K/input.c" "$K/scroll.c" "$K/scroll-bar.c" "$K/text-touch.c" \
	"$K/text-bar.c" "$K/text-select.c" "$K/ui.c" "$K/widgets.c" \
	"$K/field.c" "$K/text-area.c" "$K/list.c" "$K/cards.c"
compile kl "$UI_FLAGS" \
	"$L/gesture.c" "$L/motion.c" "$L/scroll.c" "$L/scroll-pad.c" "$L/translate.c" \
	"$U/picture/color-glyph.c" \
	userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c userland/base/libz/checksum.c \
	"$U/libpng/read.c"
compile tt "$TT_FLAGS" "$U"/libtruetype/*.c
# One app's view: its own compile of the test and its view, linked with the rest.
run_app() {
	name=$1
	macro=$2
	shift 2
	test_obj="$OUT/obj/test-$name.o"
	bin="$OUT/media-words-$name"
	extra_obj=""
	timeout 120 "$CC" $STRICT $SAN -D"$macro" -c tests/media-words-host-test.c -o "$test_obj" || exit 2
	for src in "$@"; do
		obj="$OUT/obj/$name-$(basename "$src" .c).o"
		timeout 120 "$CC" $UI_FLAGS $SAN -c "$src" -o "$obj" || exit 2
		extra_obj="$extra_obj $obj"
	done
	timeout 120 "$CC" $SAN -o "$bin" "$test_obj" $extra_obj $OBJECTS -lm || exit 2
	timeout 120 "$bin" \
		"$U/fonts/mahora/Mahora-Regular.ttf" \
		"$U/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf" \
		"$U/locale" || FAILS=$((FAILS + 1))
}

FAILS=0
run_app music MEDIA_WORDS_MUSIC "$U/music/view.c"
run_app photos MEDIA_WORDS_PHOTOS "$U/photos/view.c" "$U/photos/pick.c" "$U/photos/zoom.c"

if [ "$FAILS" -ne 0 ]; then
	echo "media-words-host-test: FAIL ($FAILS)"
	exit 1
fi
echo "media-words-host-test: PASS"
