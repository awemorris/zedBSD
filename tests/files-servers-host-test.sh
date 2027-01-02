#!/bin/sh
# Builds and runs tests/files-servers-host-test.c (the Servers group of Files'
# sidebar) against Files' cloud, server, drawing and libonline control sources
# under ASan+UBSan and TSan.
#
#   sh tests/files-servers-host-test.sh [OUTDIR]
#
# The last line is `files-servers: PASS` or `files-servers: FAIL (N)`; exits 2
# if it cannot build.  With SHOTS=DIR the ASan run writes its frames there.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/files-servers-host-test}
CC=${CC:-cc}

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" "$OUT/obj-asan" "$OUT/obj-tsan" || exit 2
OUT=$(cd "$OUT" && pwd -P) || exit 2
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
O=$U/libonline
SAN_ASAN="-fsanitize=address,undefined -fno-sanitize-recover=all"
SAN_TSAN="-fsanitize=thread"
WRAP="-Wl,--wrap=open -Wl,--wrap=stat -Wl,--wrap=lstat -Wl,--wrap=statvfs -Wl,--wrap=opendir"

STRICT="-std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror -Wdeclaration-after-statement -I$OUT/inc -I. -I$F -I$L -idirafter $ROOT/include/libc"
FILES_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-maybe-uninitialized -Wno-format-truncation -I$OUT/inc -I. -I$F -I$K -I$L -I$U/libtruetype -idirafter $ROOT/include/libc"
UI_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-maybe-uninitialized -I$OUT/inc -I. -I$K -I$L -I$U/libtruetype -idirafter $ROOT/include/libc"
TT_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -w -I$OUT/inc -I. -I$U/libtruetype"

build_variant() {
	objdir=$1
	san=$2
	bin=$3
	OBJECTS=""
	for src in "$F/cloud.c" "$F/servers.c"; do
		obj="$objdir/cl-$(basename "$src" .c).o"
		timeout 120 "$CC" $STRICT $san -c "$src" -o "$obj" || return 2
		OBJECTS="$OBJECTS $obj"
	done
	for src in "$O/control.c" "$O/json.c"; do
		obj="$objdir/ol-$(basename "$src" .c).o"
		timeout 120 "$CC" $FILES_FLAGS $san -include "$ROOT/tests/accountd-peer-host.h" -c "$src" -o "$obj" || return 2
		OBJECTS="$OBJECTS $obj"
	done
	timeout 120 "$CC" $FILES_FLAGS $san -c "$U/mediastorage/json.c" -o "$objdir/mj-json.o" || return 2
	OBJECTS="$OBJECTS $objdir/mj-json.o"
	for src in "$U/panes/panes.c" "$U/panes/panes-keep.c" "$F/ui-panes.c"; do
		obj="$objdir/pn-$(basename "$src" .c).o"
		timeout 120 "$CC" $STRICT $san -c "$src" -o "$obj" || return 2
		OBJECTS="$OBJECTS $obj"
	done
	timeout 120 "$CC" $FILES_FLAGS $san -c tests/files-servers-host-test.c -o "$objdir/test.o" || return 2
	OBJECTS="$OBJECTS $objdir/test.o"
	for src in \
		"$F/work.c" "$F/read.c" "$F/ui.c" "$F/desktop-folder.c" "$U/user-dirs-write.c" "$F/palette.c" "$F/ui-tabs.c" "$F/ui-grid.c" "$F/dir.c" "$F/counts.c" \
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

build_variant "$OUT/obj-asan" "$SAN_ASAN" "$OUT/files-servers-asan" || exit 2
build_variant "$OUT/obj-tsan" "$SAN_TSAN" "$OUT/files-servers-tsan" || exit 2

FONTS=$U/fonts
mkdir -p "$ROOT/build/tmp" || exit 2
work_asan=$(mktemp -d "$ROOT/build/tmp/sXXX") || exit 2
work_tsan=$(mktemp -d "$ROOT/build/tmp/uXXX") || exit 2

timeout 300 "$OUT/files-servers-asan" \
	"$FONTS/mahora/Mahora-Regular.ttf" \
	"$FONTS/droid-sans-fallback/DroidSansFallbackFull.ttf" \
	"$work_asan" ${SHOTS:+"$SHOTS"} || exit 1

exec timeout 300 "$OUT/files-servers-tsan" \
	"$FONTS/mahora/Mahora-Regular.ttf" \
	"$FONTS/droid-sans-fallback/DroidSansFallbackFull.ttf" \
	"$work_tsan"
