#!/bin/sh
# Builds tests/browser-library-view-host-test.c with the browser shell's history
# and bookmarks window and libkeiland's drawing, text and widgets, runs it in the zone of
# Tokyo with ASan and UBSan, and times a frame of 50,000 rows in an -O2 build
# without them, from the top of the tree.  The pictures are left in OUTDIR as
# PPM files, and as PNG files when python3 has PIL.
# Last line: browser-library-view-host-test: PASS or FAIL.
#   sh tests/browser-library-view-host-test.sh [OUTDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-library-view-host-test
root=$(pwd)
out=${1:-build/tmp/browser-library-view}
mkdir -p "$out/include/truetype" "$out/include/keiland"
out=$(cd "$out" && pwd)
cc=${HOST_CC:-cc}

cp include/libc/truetype/truetype.h "$out/include/truetype/"
cp include/libc/keiland/keiland*.h "$out/include/keiland/"
for file in png zlib webp jpeglib.h gif_lib.h; do
	ln -sfn "$root/include/libc/$file" "$out/include/$file"
done

desktop=userland/desktop
ui=$desktop/libkeiland/ui
keiland=$desktop/libkeiland
shell=$desktop/browser/shell
sources="tests/browser-library-view-host-test.c $shell/library-view.c $shell/library-sheet.c $shell/library-side.c $shell/library-rows.c
	$shell/history.c $shell/bookmark.c $shell/location.c $desktop/panes/panes.c
	$ui/canvas.c $ui/drop-look.c $ui/text.c $ui/icons.c $ui/icons-line.c $ui/theme.c $ui/input.c
	$ui/scroll.c $ui/scroll-bar.c $ui/text-touch.c $ui/text-bar.c $ui/text-select.c $ui/ui.c
	$ui/widgets.c $ui/field.c $ui/text-area.c $ui/list.c $ui/cards.c
	$keiland/gesture.c $keiland/motion.c $keiland/scroll.c $keiland/scroll-pad.c $keiland/translate.c
	$desktop/picture/color-glyph.c userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c
	userland/base/libz/checksum.c $desktop/libpng/read.c"
flags="-std=gnu11 -D_GNU_SOURCE -g -Wall -Wextra -Werror -I$out/include -I. -I$ui -I$desktop/libtruetype -I$desktop/browser"
wraps="-Wl,--wrap=kl_text_draw_fit -Wl,--wrap=kl_text_draw -Wl,--wrap=kl_list_row"
# shellcheck disable=SC2086
$cc $flags -O1 -fsanitize=address,undefined -fno-sanitize-recover=all $sources $desktop/libtruetype/*.c \
    $wraps -lpthread -lm -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
# shellcheck disable=SC2086
$cc $flags -O2 $sources $desktop/libtruetype/*.c $wraps -lpthread -lm -o "$out/speed" ||
	{ echo "$name: FAIL (build of the timing)"; exit 1; }

fonts=$desktop/fonts
failed=0
TZ=Asia/Tokyo ASAN_OPTIONS=detect_leaks=1 timeout 180 "$out/test" "$out" "$fonts/mahora/Mahora-Regular.ttf" \
    "$fonts/droid-sans-fallback/DroidSansFallbackFull.ttf" || failed=1
TZ=Asia/Tokyo timeout 180 "$out/speed" "$out" "$fonts/mahora/Mahora-Regular.ttf" \
    "$fonts/droid-sans-fallback/DroidSansFallbackFull.ttf" speed || failed=1

# PNG copies of the pictures, to look at.
/usr/bin/python3 - "$out" <<'PY' || true
import glob, os, sys
try:
    from PIL import Image
except ImportError:
    sys.exit(0)
for name in glob.glob(os.path.join(sys.argv[1], '*.ppm')):
    Image.open(name).save(name[:-4] + '.png')
PY

if [ "$failed" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
