#!/bin/sh
# Builds and runs tests/files-desktop-folder-host-test.c against all of Files'
# sources that do not talk to the compositor, and libkeiland, under ASan and
# UBSan.  The host's stand-ins are those of tests/files-async-host-test.c,
# built without its main and with its records of words renamed; the test
# tells the cloud storage folders itself, so cloud-none.c's are renamed.
#
#   sh tests/files-desktop-folder-host-test.sh [OUTDIR]
#
# The last line is `files-desktop-folder: PASS` or `FAIL (N)`; exits 2 if it
# cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/files-desktop-folder-host-test}
CC=${CC:-cc}

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" "$OUT/obj" || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT/include/libc/sha2.h" "$OUT/inc/" || exit 2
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
		timeout 120 "$CC" $flags $SAN -pthread -c "$src" -o "$obj" || exit 2
		OBJECTS="$OBJECTS $obj"
	done
}

OBJECTS=""
STRICT="-std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror -Wdeclaration-after-statement -I$OUT/inc -I. -I$F -I$L -idirafter $ROOT/include/libc"
FILES_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-maybe-uninitialized -Wno-format-truncation -I$OUT/inc -I. -I$F -I$K -I$L -I$U/libtruetype -idirafter $ROOT/include/libc"
UI_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-maybe-uninitialized -I$OUT/inc -I. -I$K -I$L -I$U/libtruetype -idirafter $ROOT/include/libc"
TT_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -w -I$OUT/inc -I. -I$U/libtruetype"

compile pn "$STRICT" \
	"$U/panes/panes.c" "$U/panes/panes-keep.c" "$F/ui-panes.c"
compile stubs "$FILES_FLAGS -Dmain=files_async_unused_main -D__wrap_kl_text_draw=files_async_text_draw -D__wrap_kl_text_draw_fit=files_async_text_draw_fit -Wno-missing-prototypes" \
	tests/files-async-host-test.c
compile test "$FILES_FLAGS -Wdeclaration-after-statement" \
	tests/files-desktop-folder-host-test.c
compile fm "$FILES_FLAGS" \
	"$F/ui.c" "$F/desktop-folder.c" "$U/user-dirs-write.c" "$F/palette.c" "$F/ui-tabs.c" "$F/ui-grid.c" "$F/dir.c" "$F/counts.c" \
	"$F/work.c" "$F/read.c" "$F/mime.c" "$F/places.c" \
	"$F/devices.c" "$F/mounts.c" "$F/actions.c" "$F/undo.c" "$F/task.c" \
	"$F/task-run.c" "$F/trash.c" "$F/clip.c" "$F/ui-input.c" "$F/suggest.c" "$F/ui-list.c" \
	"$F/ui-scrollbar.c" "$F/ui-field.c" "$F/rename.c" "$F/ui-widgets.c" \
	"$F/select.c" "$F/ui-overlay.c" "$F/ui-preview.c" "$F/ui-info.c" \
	"$F/ui-help.c" "$F/ui-home.c" "$F/ui-search.c" "$F/ui-drag.c" \
	"$F/ui-menu.c" "$F/ui-context.c" "$F/ui-desktop.c" \
	"$F/ui-desktop-drag.c" "$F/ui-desktop-actions.c" "$F/desktop-layout.c" \
	"$F/search.c" "$F/thumb.c" "$F/thumb-cache.c" "$F/peek.c" "$F/info.c" \
	"$F/apps.c" "$U/open-with/open-with.c" "$F/touch.c" "$U/artwork/mark.c" \
	"$F/extract.c" "$F/ui-titlebar.c" src/libc/openbsd-sha2.c
compile cloud "$FILES_FLAGS -Dfm_cloud_places=files_cloud_none_places" \
	"$F/cloud-none.c"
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

timeout 120 "$CC" $SAN -pthread \
	-Wl,--wrap=opendir,--wrap=stat,--wrap=lstat,--wrap=open,--wrap=read,--wrap=kl_text_draw,--wrap=kl_text_draw_fit \
	-o "$OUT/files-desktop-folder-host-test" $OBJECTS -lm || exit 2

work_dir=$(mktemp -d "$OUT/run.XXXXXX") || exit 2
exec timeout 120 "$OUT/files-desktop-folder-host-test" \
	"$U/fonts/mahora/Mahora-Regular.ttf" \
	"$work_dir"
