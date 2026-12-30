#!/bin/sh
# Builds and runs tests/media-panes-host-test.c separately against Music,
# Photos, and Phone views with userland/desktop/panes and libkeiland under
# ASan and UBSan, using a temporary HOME under OUTDIR.
#
#   sh tests/media-panes-host-test.sh [OUTDIR]
#
# The last line is `media-panes-host-test: PASS` or `media-panes-host-test: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/media-panes-host-test}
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

compile pn "$STRICT" "$U/panes/panes.c" "$U/panes/panes-keep.c"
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

FONT=$U/fonts/mahora/Mahora-Regular.ttf
FALLBACK=$U/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf
FAILS=0

run_app() {
	name=$1
	macro=$2
	view_src=$3
	shift 3
	test_obj="$OUT/obj/test-$name.o"
	view_obj="$OUT/obj/view-$name.o"
	bin="$OUT/media-panes-$name"
	home_dir=$(mktemp -d "$OUT/home-$name.XXXXXX") || exit 2

	timeout 120 "$CC" $STRICT $SAN -D"$macro" -c tests/media-panes-host-test.c -o "$test_obj" || exit 2
	timeout 120 "$CC" $UI_FLAGS $SAN -c "$view_src" -o "$view_obj" || exit 2
	extra_obj=""
	for src in "$@"; do
		obj="$OUT/obj/extra-$name-$(basename "$src" .c).o"
		timeout 120 "$CC" $UI_FLAGS $SAN -c "$src" -o "$obj" || exit 2
		extra_obj="$extra_obj $obj"
	done
	timeout 120 "$CC" $SAN -o "$bin" "$test_obj" "$view_obj" $extra_obj $OBJECTS -lm || exit 2
	timeout 300 "$bin" "$FONT" "$FALLBACK" "$home_dir"
	rc=$?
	if [ "$rc" -ne 0 ]; then
		FAILS=$((FAILS + 1))
	fi
}

run_app music MEDIA_TEST_MUSIC "$U/music/view.c"
run_app photos MEDIA_TEST_PHOTOS "$U/photos/view.c" "$U/photos/pick.c" "$U/photos/zoom.c"
run_app phone MEDIA_TEST_PHONE "$U/phone/view.c"

if [ "$FAILS" -ne 0 ]; then
	echo "media-panes-host-test: FAIL ($FAILS)"
	exit 1
fi
echo "media-panes-host-test: PASS"
exit 0
