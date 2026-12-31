#!/bin/sh
# Builds tests/calendar-view-host-test.c over Calendar's view, model, store and
# dates, its line pictures, and libkeiland's drawing, text and widgets, and runs
# it under AddressSanitizer and UndefinedBehaviorSanitizer on a folder of its
# own.  It draws and drives the view as the window would and checks what the
# view logs: clicks, drags, the editor, the week and the day, and a repeating
# event.  Pictures of the frames are written beside the program.
#
#   sh tests/calendar-view-host-test.sh [WORKDIR]
#
# The last line is `calendar-view-host-test: PASS` or a failure; exits 2
# if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/calendar-view}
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
	tests/calendar-view-host-test.c $C/view.c $C/side.c $C/editor.c $C/ask.c $C/sheet.c $C/copy-page.c $C/meeting.c $C/meeting-draw.c $C/wish.c $C/undo.c $C/store.c $C/model.c $C/core/event.c $C/core/event-ics.c $C/core/folder.c $C/core/copy.c $C/core/alarm.c $C/core/ical.c $C/core/recur.c $C/core/zone.c $C/core/zone-data.c $C/core/windows-zones.c $C/date.c $C/event-text.c $C/labels.c $C/icons.c \
	$U/panes/panes.c \
	$K/canvas.c $K/text.c $K/icons.c $K/icons-line.c $K/theme.c $K/input.c $K/scroll.c $K/scroll-bar.c \
	$K/text-touch.c $K/text-bar.c $K/text-select.c $K/ui.c $K/widgets.c $K/field.c $K/text-area.c $K/list.c $K/cards.c \
	$L/gesture.c $L/motion.c $L/scroll.c $L/scroll-pad.c \
	$U/libtruetype/*.c $U/picture/color-glyph.c \
	$L/translate.c userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c userland/base/libz/checksum.c \
	$U/libpng/read.c -Wl,--wrap=kl_text_draw,--wrap=kl_text_draw_fit,--wrap=kl_text_fit -pthread -lm -o "$WORK/calendar-view-host-test" || exit 2

folder=$(mktemp -d "$WORK/data.XXXXXX") || exit 2
F=$U/fonts
exec timeout 300 "$WORK/calendar-view-host-test" $F/mahora/Mahora-Regular.ttf $F/droid-sans-fallback/DroidSansFallbackFull.ttf "$WORK/pic" "$folder/Calendar"
