#!/bin/sh
# Builds tests/calendar-sheet-host-test.c over Calendar's page for the changes
# that could not be made, the view, editor, model and store and libkeiland's
# drawing, text and widgets, and runs it under AddressSanitizer and
# UndefinedBehaviorSanitizer.  Pictures of the frames are written beside the
# program.
#
#   sh tests/calendar-sheet-host-test.sh [WORKDIR]
#
# The last line is `calendar-sheet: PASS` or `calendar-sheet: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/calendar-sheet}
CC=${CC:-cc}

mkdir -p "$WORK/inc/truetype" "$WORK/inc/keiland" || exit 2
export TMPDIR="$WORK"
cp "$ROOT/include/libc/truetype/truetype.h" "$WORK/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$WORK/inc/keiland/" || exit 2
for name in crypto ssl png zlib webp jpeglib.h gif_lib.h; do
	ln -sfn "$ROOT/include/libc/$name" "$WORK/inc/$name" || exit 2
done

# The same warning is left off as in the editor's test.
cd "$ROOT" || exit 2
U=userland/desktop
K=$U/libkeiland/ui
L=$U/libkeiland
C=$U/calendar
timeout 600 $CC -std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-maybe-uninitialized -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	-I"$WORK/inc" -I. -I$K -I$U/libtruetype -idirafter include/libc \
	tests/calendar-sheet-host-test.c $C/trouble.c $C/sheet.c $C/copy-page.c $C/view.c $C/side.c $C/editor.c $C/ask.c $C/meeting.c $C/meeting-draw.c $C/wish.c $C/undo.c $C/store.c $C/model.c $C/core/event.c $C/core/event-ics.c $C/core/folder.c $C/core/copy.c $C/core/alarm.c $C/core/ical.c $C/core/recur.c $C/core/zone.c $C/core/zone-data.c $C/core/windows-zones.c $C/core/compare.c $C/core/item.c $C/core/item-group.c $C/core/record.c $C/date.c $C/event-text.c $C/labels.c $C/scene.c $C/render3d.c \
	$U/libonline/words.c $U/libonline/detail.c $U/libonline/json.c $U/mediastorage/json.c \
	$U/panes/panes.c \
	$K/canvas.c $K/text.c $K/icons.c $K/icons-line.c $K/theme.c $K/input.c $K/scroll.c $K/scroll-bar.c \
	$K/text-touch.c $K/text-bar.c $K/text-select.c $K/widgets.c $K/field.c $K/text-area.c $K/list.c $K/cards.c \
	$L/gesture.c $L/motion.c $L/scroll.c $L/scroll-pad.c \
	$U/libtruetype/*.c $U/picture/color-glyph.c \
	$L/translate.c userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c userland/base/libz/checksum.c \
	$U/libpng/read.c src/libc/openbsd-sha2.c -pthread -lm -o "$WORK/calendar-sheet-host-test" || exit 2

F=$U/fonts
timeout 300 "$WORK/calendar-sheet-host-test" $F/mahora/Mahora-Regular.ttf $F/droid-sans-fallback/DroidSansFallbackFull.ttf "$WORK/pic" || exit 1
DARK=1 exec timeout 300 "$WORK/calendar-sheet-host-test" $F/mahora/Mahora-Regular.ttf $F/droid-sans-fallback/DroidSansFallbackFull.ttf "$WORK/pic-dark"
