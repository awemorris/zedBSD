#!/bin/sh
# Builds and runs tests/files-today-keys-host-test.c against Files' drawing
# and input sources and libkeiland under ASan and UBSan.  The host's
# stand-ins (compositor, settings, file operations) are those of
# tests/files-panes-host-test.c, built without its main and with its list of
# recent files renamed, so that this test gives its own.
#
#   sh tests/files-today-keys-host-test.sh [OUTDIR]
#
# The last line is `files-today-keys-host-test: PASS` or `FAIL (N)`; exits 2
# if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/files-today-keys-host-test}
CC=${CC:-cc}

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
STRICT="-std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror -Wdeclaration-after-statement -I$OUT/inc -I. -I$F -I$L"
FILES_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-maybe-uninitialized -Wno-format-truncation -I$OUT/inc -I. -I$F -I$K -I$L -I$U/libtruetype"
UI_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-maybe-uninitialized -I$OUT/inc -I. -I$K -I$L -I$U/libtruetype"
TT_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -w -I$OUT/inc -I. -I$U/libtruetype"

compile pn "$STRICT" \
	"$U/panes/panes.c" "$U/panes/panes-keep.c" "$F/ui-panes.c"
compile stubs "$FILES_FLAGS -Dmain=files_panes_unused_main -Dkl_recent_list=files_panes_unused_recent_list" \
	tests/files-panes-host-test.c
compile test "$FILES_FLAGS -Wdeclaration-after-statement" \
	tests/files-today-keys-host-test.c
compile fm "$FILES_FLAGS" \
	"$F/work.c" "$F/read.c" "$F/ui.c" "$F/desktop-folder.c" "$U/user-dirs-write.c" "$F/palette.c" "$F/ui-tabs.c" "$F/ui-grid.c" "$F/dir.c" "$F/counts.c" \
	"$F/mime.c" "$F/places.c" "$F/cloud-none.c" "$F/devices.c" "$F/mounts.c" \
	"$F/ui-input.c" "$F/suggest.c" "$F/ui-list.c" "$F/ui-scrollbar.c" "$F/ui-field.c" \
	"$F/rename.c" "$F/ui-widgets.c" "$F/select.c" "$F/ui-overlay.c" \
	"$F/ui-preview.c" "$F/ui-info.c" "$F/ui-help.c" "$F/ui-home.c" \
	"$F/ui-search.c" "$F/ui-drag.c" "$F/touch.c" "$U/artwork/mark.c"
compile ui "$UI_FLAGS" \
	"$K/canvas.c" "$K/text.c" "$K/icons.c" "$K/icons-line.c" "$K/theme.c" \
	"$K/input.c" "$K/scroll.c" "$K/scroll-bar.c" "$K/text-touch.c" \
	"$K/text-bar.c" "$K/text-select.c" "$K/ui.c" "$K/widgets.c" \
	"$K/field.c" "$K/text-area.c" "$K/list.c" "$K/cards.c" "$K/views.c"
compile kl "$UI_FLAGS" \
	"$L/gesture.c" "$L/motion.c" "$L/scroll.c" "$L/scroll-pad.c" "$L/translate.c" \
	"$L/settings-cache.c" "$L/settings-app.c" \
	"$U/settings-keys/settings-keys.c" \
	"$U/picture/color-glyph.c" \
	userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c \
	userland/base/libz/checksum.c "$U/libpng/read.c"
compile tt "$TT_FLAGS" "$U"/libtruetype/*.c

timeout 120 "$CC" $SAN -o "$OUT/files-today-keys-host-test" $OBJECTS -lm -pthread || exit 2

work_dir=$(mktemp -d "$OUT/run.XXXXXX") || exit 2
FONTS=$U/fonts
exec timeout 300 "$OUT/files-today-keys-host-test" \
	"$FONTS/mahora/Mahora-Regular.ttf" \
	"$FONTS/droid-sans-fallback/DroidSansFallbackFull.ttf" \
	"$work_dir"
