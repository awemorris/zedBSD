#!/bin/sh
# Builds and runs tests/phone-words-host-test.c (Phone's words: the same
# messages kept and drawn in English and in Japanese, the message files the
# same bytes in both) against the view, the store and libkeiland's widgets
# under ASan and UBSan, with its stores made under OUTDIR.
#
#   sh tests/phone-words-host-test.sh [OUTDIR]
#
# The last line is `phone-words: PASS` or `phone-words: FAIL (N)`; exits 2 if
# it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/phone-words-host-test}
CC=${CC:-cc}

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" "$OUT/obj" || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2
for name in crypto ssl png zlib webp jpeglib.h gif_lib.h; do
	ln -sfn "$ROOT/include/libc/$name" "$OUT/inc/$name" || exit 2
done

cd "$ROOT" || exit 2
STORES=$(mktemp -d "$OUT/stores.XXXXXX") || exit 2
U=userland/desktop
K=$U/libkeiland/ui
L=$U/libkeiland
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"
OBJECTS=""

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

STRICT="-std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror -Wdeclaration-after-statement -I$OUT/inc -I. -I$L"
UI_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-maybe-uninitialized -I$OUT/inc -I. -I$K -I$L -I$U/libtruetype"
TT_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -w -I$OUT/inc -I. -I$U/libtruetype"

compile phone "$STRICT" "$U/phone/store.c" "$U/phone/phonebook.c" "$U/panes/panes.c"
compile ui "$UI_FLAGS" \
	"$K/canvas.c" "$K/text.c" "$K/icons.c" "$K/icons-line.c" "$K/theme.c" \
	"$K/input.c" "$K/scroll.c" "$K/scroll-bar.c" "$K/text-touch.c" \
	"$K/text-bar.c" "$K/text-select.c" "$K/ui.c" "$K/widgets.c" \
	"$K/field.c" "$K/text-area.c" "$K/list.c" "$K/cards.c"
compile kl "$UI_FLAGS" \
	"$L/gesture.c" "$L/motion.c" "$L/scroll.c" "$L/scroll-pad.c" "$L/translate.c" \
	"$L/settings-cache.c" "$L/settings-app.c" \
	"$U/settings-keys/settings-keys.c" \
	"$U/picture/color-glyph.c" \
	userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c userland/base/libz/checksum.c \
	"$U/libpng/read.c"
compile tt "$TT_FLAGS" "$U"/libtruetype/*.c

# The test builds the view in (it checks the view's own date function) and records what the text renderer draws.
timeout 120 "$CC" $UI_FLAGS $SAN -c tests/phone-words-host-test.c -o "$OUT/obj/test.o" || exit 2
timeout 120 "$CC" $SAN -Wl,--wrap=kl_text_draw -Wl,--wrap=kl_text_draw_fit -o "$OUT/phone-words-host-test" "$OUT/obj/test.o" $OBJECTS -lm || exit 2
timeout 300 "$OUT/phone-words-host-test" "$STORES" "$ROOT/$U/fonts/mahora/Mahora-Regular.ttf" "$ROOT/$U/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf" "$U/locale"
