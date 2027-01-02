#!/bin/sh
# Builds and runs tests/files-server-delete-host-test.c (Files' removal of the
# files of the servers of Remote Files) under ASan+UBSan, from the top of the
# tree.  Every file the check makes is under a new directory in OUTDIR, which
# must be below build/tmp.  Last line: PASS or FAIL.
#
#   sh tests/files-server-delete-host-test.sh [OUTDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd -P)
OUT=${1:-$ROOT/build/tmp/files-server-delete-host-test}
CC=${CC:-cc}
resolved=$(realpath -m -- "$OUT") || exit 2
case "$resolved" in
	"$ROOT/build/tmp/"?*) ;;
	*)
		echo "FAIL (build dir is not below $ROOT/build/tmp: $resolved)"
		exit 2
		;;
esac
OUT=$resolved

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" "$OUT/obj" || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2
for name in crypto ssl png zlib webp jpeglib.h gif_lib.h; do
	ln -sfn "$ROOT/include/libc/$name" "$OUT/inc/$name" || exit 2
done

cd "$ROOT" || exit 2
U=userland/desktop
F=$U/files
K=$U/libkeiland/ui
L=$U/libkeiland
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"
WRAP="-Wl,--wrap=stat -Wl,--wrap=lstat -Wl,--wrap=fstat -Wl,--wrap=strdup -Wl,--wrap=calloc"
STRICT="-std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror -Wdeclaration-after-statement -I$OUT/inc -I. -I$F -I$L -idirafter $ROOT/include/libc"
FILES_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-maybe-uninitialized -Wno-format-truncation -I$OUT/inc -I. -I$F -I$K -I$L -I$U/libtruetype -idirafter $ROOT/include/libc"
UI_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-maybe-uninitialized -I$OUT/inc -I. -I$K -I$L -I$U/libtruetype -idirafter $ROOT/include/libc"
TT_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -w -I$OUT/inc -I. -I$U/libtruetype"

build_variant() {
	objdir=$1
	san=$2
	bin=$3
	OBJECTS=""
	for src in "$U/panes/panes.c" "$U/panes/panes-keep.c" "$F/ui-panes.c"; do
		obj="$objdir/pn-$(basename "$src" .c).o"
		timeout 120 "$CC" $STRICT $san -c "$src" -o "$obj" || return 2
		OBJECTS="$OBJECTS $obj"
	done
	timeout 120 "$CC" $FILES_FLAGS $san -c tests/files-server-delete-host-test.c -o "$objdir/test.o" || return 2
	OBJECTS="$OBJECTS $objdir/test.o"
	for src in \
		"$F/work.c" "$F/read.c" "$F/cloud-none.c" "$F/ui.c" "$F/desktop-folder.c" "$U/user-dirs-write.c" "$F/palette.c" "$F/ui-tabs.c" "$F/ui-grid.c" "$F/dir.c" "$F/counts.c" \
		"$F/mime.c" "$F/places.c" "$F/devices.c" "$F/mounts.c" \
		"$F/actions.c" "$F/undo.c" "$F/task.c" "$F/task-run.c" "$F/trash.c" "$F/clip.c" \
		"$F/ui-input.c" "$F/suggest.c" "$F/ui-list.c" "$F/ui-scrollbar.c" "$F/ui-field.c" \
		"$F/rename.c" "$F/ui-widgets.c" "$F/select.c" "$F/ui-overlay.c" \
		"$F/ui-preview.c" "$F/ui-info.c" "$F/ui-help.c" "$F/ui-home.c" \
		"$F/ui-search.c" "$F/ui-drag.c" "$F/ui-menu.c" "$F/ui-context.c" \
		"$F/ui-desktop.c" "$F/ui-desktop-drag.c" "$F/ui-desktop-actions.c" \
		"$F/desktop-layout.c" "$F/search.c" "$F/thumb.c" "$F/thumb-cache.c" \
		"$F/peek.c" "$F/info.c" "$F/apps.c" "$U/open-with/open-with.c" "$F/touch.c" "$U/artwork/mark.c" \
		"$F/extract.c" \
		src/libc/openbsd-sha2.c; do
		obj="$objdir/fm-$(basename "$src" .c).o"
		timeout 120 "$CC" $FILES_FLAGS $san -c "$src" -o "$obj" || return 2
		OBJECTS="$OBJECTS $obj"
	done
	for src in \
		"$K/canvas.c" "$K/text.c" "$K/icons.c" "$K/icons-line.c" "$K/theme.c" \
		"$K/input.c" "$K/scroll.c" "$K/scroll-bar.c" "$K/text-touch.c" \
		"$K/text-bar.c" "$K/text-select.c" "$K/ui.c" "$K/widgets.c" \
		"$K/field.c" "$K/text-area.c" "$K/list.c" "$K/cards.c" "$K/views.c"; do
		obj="$objdir/ui-$(basename "$src" .c).o"
		timeout 120 "$CC" $UI_FLAGS $san -c "$src" -o "$obj" || return 2
		OBJECTS="$OBJECTS $obj"
	done
	for src in \
		"$L/gesture.c" "$L/motion.c" "$L/scroll.c" "$L/scroll-pad.c" "$L/translate.c" \
		"$L/settings-cache.c" "$L/settings-app.c" \
		"$U/settings-keys/settings-keys.c" \
		"$U/picture/color-glyph.c" \
		userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c \
		userland/base/libz/checksum.c "$U/libpng/read.c"; do
		obj="$objdir/kl-$(basename "$src" .c).o"
		timeout 120 "$CC" $UI_FLAGS $san -c "$src" -o "$obj" || return 2
		OBJECTS="$OBJECTS $obj"
	done
	for src in "$U"/libtruetype/*.c; do
		obj="$objdir/tt-$(basename "$src" .c).o"
		timeout 120 "$CC" $TT_FLAGS $san -c "$src" -o "$obj" || return 2
		OBJECTS="$OBJECTS $obj"
	done
	timeout 120 "$CC" $san $WRAP -o "$bin" $OBJECTS -lm -pthread || return 2
}

build_variant "$OUT/obj" "$SAN" "$OUT/files-server-delete" || exit 2

FONTS=$U/fonts
work=$(mktemp -d "$OUT/run.XXXXXX") || exit 2
exec timeout 300 "$OUT/files-server-delete" \
	"$FONTS/mahora/Mahora-Regular.ttf" \
	"$FONTS/droid-sans-fallback/DroidSansFallbackFull.ttf" \
	"$work"
