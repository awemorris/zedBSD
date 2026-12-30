#!/bin/sh
# Builds and runs tests/calendar-panes-host-test.c over Calendar's view, window
# glue, store, dates, 3D renderer, shared panes component, and libkeiland's
# drawing, input, widgets, and application settings under ASan and UBSan.
#
#   sh tests/calendar-panes-host-test.sh [OUTDIR]
#
# The last line is `calendar-panes-host-test: PASS` or `FAIL (N)`; exits 2 if
# it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/calendar-panes-host-test}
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
C=$U/calendar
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
STRICT="-std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror -Wdeclaration-after-statement -I$OUT/inc -I."
CAL_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-maybe-uninitialized -I$OUT/inc -I. -I$C -I$K -I$L -I$U/libtruetype"
TT_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -w -I$OUT/inc -I. -I$U/libtruetype"

compile pn "$STRICT" "$U/panes/panes.c" "$U/panes/panes-keep.c"
compile test "$CAL_FLAGS -Wdeclaration-after-statement" tests/calendar-panes-host-test.c
compile cal "$CAL_FLAGS" \
	"$C/view.c" "$C/side.c" "$C/editor.c" "$C/ask.c" "$C/sheet.c" "$C/copy-page.c" "$C/meeting.c" "$C/meeting-draw.c" "$C/wish.c" "$C/undo.c" "$C/store.c" "$C/model.c" "$C/core/event.c" "$C/core/event-ics.c" "$C/core/folder.c" "$C/core/copy.c" "$C/core/alarm.c" "$C/core/ical.c" "$C/core/recur.c" "$C/core/zone.c" "$C/core/zone-data.c" "$C/core/windows-zones.c" "$C/date.c" "$C/event-text.c" "$C/labels.c" "$C/words.c" "$C/scene.c" "$C/render3d.c"
compile ui "$CAL_FLAGS" \
	"$K/canvas.c" "$K/text.c" "$K/icons.c" "$K/icons-line.c" "$K/theme.c" \
	"$K/input.c" "$K/scroll.c" "$K/scroll-bar.c" "$K/text-touch.c" \
	"$K/text-bar.c" "$K/text-select.c" "$K/ui.c" "$K/widgets.c" \
	"$K/field.c" "$K/text-area.c" "$K/list.c" "$K/cards.c"
compile kl "$CAL_FLAGS" \
	"$L/gesture.c" "$L/motion.c" "$L/scroll.c" "$L/scroll-pad.c" "$L/translate.c" \
	"$L/settings-cache.c" "$L/settings-app.c" \
	"$U/settings-keys/settings-keys.c" \
	"$U/picture/color-glyph.c" \
	userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c userland/base/libz/checksum.c \
	"$U/libpng/read.c"
compile tt "$TT_FLAGS" "$U"/libtruetype/*.c

timeout 120 "$CC" $SAN -o "$OUT/calendar-panes-host-test" $OBJECTS -pthread -lm || exit 2

home_dir=$(mktemp -d "$OUT/home.XXXXXX") || exit 2
store_dir=$(mktemp -d "$OUT/store.XXXXXX") || exit 2
F=$U/fonts
exec env HOME="$home_dir" timeout 300 "$OUT/calendar-panes-host-test" \
	"$F/mahora/Mahora-Regular.ttf" \
	"$F/droid-sans-fallback/DroidSansFallbackFull.ttf" \
	"$store_dir"
