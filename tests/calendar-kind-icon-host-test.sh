#!/bin/sh
# Builds tests/calendar-kind-icon-host-test.c over Calendar's view, store and
# dates, its line pictures, and libkeiland's drawing, text and widgets, and runs
# it under AddressSanitizer and UndefinedBehaviorSanitizer on a folder of its
# own.  It draws the panel's cards of the kinds of event and checks the colors
# of their pictures, which follow their calendars', and the circle of the day
# chosen.
#
#   sh tests/calendar-kind-icon-host-test.sh [WORKDIR]
#
# The last line is `calendar-kind-icon-host-test: PASS` or a failure; exits 2
# if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/calendar-kind-icon}
CC=${CC:-cc}

mkdir -p "$WORK/inc/truetype" "$WORK/inc/keiland" || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$WORK/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$WORK/inc/keiland/" || exit 2
for name in crypto ssl png zlib webp jpeglib.h gif_lib.h; do
	ln -sfn "$ROOT/include/libc/$name" "$WORK/inc/$name" || exit 2
done

# GCC's sanitized build reports a "may be used uninitialized" in the view's
# panel that cannot happen (one of the two branches always sets the value),
# so that one warning is left off.
cd "$ROOT" || exit 2
U=userland/desktop
K=$U/libkeiland/ui
L=$U/libkeiland
C=$U/calendar
timeout 600 $CC -std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-maybe-uninitialized -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	-I"$WORK/inc" -I. -I$K -I$U/libtruetype \
	tests/calendar-kind-icon-host-test.c $C/view.c $C/side.c $C/editor.c $C/ask.c $C/sheet.c $C/copy-page.c $C/meeting.c $C/meeting-draw.c $C/wish.c $C/undo.c $C/store.c $C/model.c $C/core/event.c $C/core/event-ics.c $C/core/folder.c $C/core/copy.c $C/core/alarm.c $C/core/ical.c $C/core/recur.c $C/core/zone.c $C/core/zone-data.c $C/core/windows-zones.c $C/date.c $C/event-text.c $C/labels.c $C/icons.c \
	$U/panes/panes.c \
	$K/canvas.c $K/text.c $K/icons.c $K/icons-line.c $K/theme.c $K/input.c $K/scroll.c $K/scroll-bar.c \
	$K/text-touch.c $K/text-bar.c $K/text-select.c $K/ui.c $K/widgets.c $K/field.c $K/text-area.c $K/list.c $K/cards.c \
	$L/gesture.c $L/motion.c $L/scroll.c $L/scroll-pad.c \
	$U/libtruetype/*.c $U/picture/color-glyph.c \
	$L/translate.c userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c userland/base/libz/checksum.c \
	$U/libpng/read.c -pthread -lm -o "$WORK/calendar-kind-icon-host-test" || exit 2

folder=$(mktemp -d "$WORK/data.XXXXXX") || exit 2
F=$U/fonts
exec timeout 300 "$WORK/calendar-kind-icon-host-test" $F/mahora/Mahora-Regular.ttf $F/droid-sans-fallback/DroidSansFallbackFull.ttf "$folder/Calendar"
