#!/bin/sh
# Builds mediastorage for the host and tests/photos-albums-host-test.c, and
# runs the checks of Photos' album rename, deletion and removal under ASan
# and UBSan, on a library of their own under OUTDIR.
#
#   sh tests/photos-albums-host-test.sh [OUTDIR]
#
# The last line is `photos-albums-host-test: PASS (N checks)` or FAIL; exits
# 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/photos-albums-host-test}
CC=${CC:-cc}

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2
HOME_DIR=$(mktemp -d "$OUT/home.XXXXXX") || exit 2

cd "$ROOT" || exit 2
U=userland/desktop
M=$U/mediastorage
P=$U/photos
FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-format-truncation -fsanitize=address,undefined -fno-sanitize-recover=all -I$OUT/inc -I. -I$P"

# The media library's program, its import and notice stood in for.
timeout 120 "$CC" $FLAGS -c -DPHOTOS_ALBUMS_STUBS tests/photos-albums-host-test.c -o "$OUT/stubs.o" || exit 2
timeout 120 "$CC" $FLAGS $M/main.c $M/database.c $M/json.c $P/cache-folders.c $P/library.c $P/snapshot.c "$OUT/stubs.o" \
	-o "$OUT/mediastorage" || exit 2

# Photos' window code (main.c, built into the test) with its view and libkeiland's
# drawing and widgets; the window itself and the compositor are stood in for.
for name in crypto ssl png zlib webp jpeglib.h gif_lib.h; do
	ln -sfn "$ROOT/include/libc/$name" "$OUT/inc/$name" || exit 2
done
mkdir -p "$OUT/obj" || exit 2
L=$U/libkeiland
K=$L/ui
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"
STRICT="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-format-truncation -ffunction-sections -fdata-sections $SAN -I$OUT/inc -I. -I$P -I$L"
UI_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-maybe-uninitialized -ffunction-sections -fdata-sections $SAN -I$OUT/inc -I. -I$K -I$L -I$U/libtruetype"
TT_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -w -ffunction-sections -fdata-sections $SAN -I$OUT/inc -I. -I$U/libtruetype"
OBJECTS=""
compile() {
	prefix=$1
	flags=$2
	shift 2
	for src in "$@"; do
		obj="$OUT/obj/$prefix-$(basename "$src" .c).o"
		timeout 120 "$CC" $flags -c "$src" -o "$obj" || exit 2
		OBJECTS="$OBJECTS $obj"
	done
}
compile app "$STRICT" tests/photos-albums-host-test.c $P/view.c $P/pick.c $P/zoom.c $P/pan.c $P/library.c $P/snapshot.c $P/exif.c \
	$U/panes/panes.c $U/panes/panes-keep.c $U/drop-path/drop-path.c
compile ui "$UI_FLAGS" \
	$K/canvas.c $K/text.c $K/icons.c $K/icons-line.c $K/theme.c $K/input.c $K/scroll.c $K/scroll-bar.c \
	$K/text-touch.c $K/text-bar.c $K/text-select.c $K/ui.c $K/widgets.c $K/field.c $K/text-area.c $K/list.c $K/cards.c
compile kl "$UI_FLAGS" \
	$L/gesture.c $L/motion.c $L/scroll.c $L/scroll-pad.c $L/translate.c $L/settings-cache.c $L/settings-app.c \
	$U/settings-keys/settings-keys.c $U/picture/color-glyph.c $U/picture/png-write.c \
	userland/base/libz/deflate.c userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c userland/base/libz/checksum.c \
	$U/libpng/read.c
compile tt "$TT_FLAGS" $U/libtruetype/*.c
timeout 120 "$CC" $SAN -Wl,--gc-sections -o "$OUT/photos-albums-host-test" $OBJECTS -lm || exit 2
mkdir -p "$OUT/shots" || exit 2
timeout 300 "$OUT/photos-albums-host-test" "$OUT/mediastorage" "$HOME_DIR" \
	$U/fonts/mahora/Mahora-Regular.ttf $U/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf "$OUT/shots"
