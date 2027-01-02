#!/bin/sh
# Builds and runs tests/keiland-chrome-text-host-test.c, the long text of the
# title bar's box of the layer for a plain Wayland compositor
# (apps/libkeiland/linux/edit-text.c and chrome-field.c) with libkeiland's
# drawing, text, widgets and libtruetype, from the top of the tree: its
# checks under ASan+UBSan, then the time of a key's frame without them at
# -O2.  Last line: PASS or FAIL.
#
#   sh tests/keiland-chrome-text-host-test.sh [OUTDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
name=keiland-chrome-text-host-test
root=$(pwd)
out=${1:-build/tmp/keiland-chrome-text}
mkdir -p "$out/include/truetype" "$out/checked" "$out/timed" || exit 1
cp include/libc/truetype/truetype.h "$out/include/truetype/" || exit 1
for header in crypto ssl png zlib webp jpeglib.h gif_lib.h; do
	ln -sfn "$root/include/libc/$header" "$out/include/$header" || exit 1
done

desktop=userland/desktop
ui=$desktop/libkeiland/ui
keiland=$desktop/libkeiland
include="-I$out/include -Iapps/keiland/include -I. -I$ui -I$desktop/libtruetype"
sources="tests/$name.c apps/libkeiland/linux/chrome-field.c apps/libkeiland/linux/edit-text.c
	$ui/canvas.c $ui/drop-look.c $ui/text.c $ui/icons.c $ui/icons-line.c $ui/theme.c $ui/input.c $ui/scroll.c
	$ui/scroll-bar.c $ui/text-touch.c $ui/text-bar.c $ui/text-select.c $ui/ui.c $ui/widgets.c $ui/list.c
	$keiland/gesture.c $keiland/motion.c $keiland/scroll.c $keiland/scroll-pad.c $keiland/translate.c
	$desktop/picture/color-glyph.c userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c
	userland/base/libz/checksum.c $desktop/libpng/read.c"

# build DIR FLAGS: compiles the sources and libtruetype into DIR and links DIR/test.
build() {
	directory=$1
	flags="$2 -D_GNU_SOURCE -ffunction-sections -fdata-sections"
	objects=""
	for source in $sources; do
		object="$directory/$(echo "$source" | tr '/' '-' | sed 's/\.c$/.o/')"
		${CC:-cc} -std=gnu11 -Wall -Wextra -Werror -Wno-maybe-uninitialized $flags $include -c "$source" -o "$object" || return 1
		objects="$objects $object"
	done
	for source in $desktop/libtruetype/*.c; do
		object="$directory/truetype-$(basename "$source" .c).o"
		${CC:-cc} -std=gnu11 -w $flags $include -c "$source" -o "$object" || return 1
		objects="$objects $object"
	done
	# shellcheck disable=SC2086
	${CC:-cc} $2 -Wl,--gc-sections $objects -lpthread -lm -o "$directory/test"
}

{
	build "$out/checked" "-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all" &&
		build "$out/timed" "-O2"
} > "$out/build.log" 2>&1 || {
	cat "$out/build.log"
	echo "$name: FAIL (build)"
	exit 1
}

fonts=$desktop/fonts
regular=$fonts/mahora/Mahora-Regular.ttf
fallback=$fonts/droid-sans-fallback/DroidSansFallbackFull.ttf

timeout 120 "$out/checked/test" "$regular" "$fallback" > "$out/run.log" 2>&1 || {
	cat "$out/run.log"
	echo "$name: FAIL (run)"
	exit 1
}
cat "$out/run.log"

timeout 120 "$out/timed/test" "$regular" "$fallback" time > "$out/time.log" 2>&1 || {
	cat "$out/time.log"
	echo "$name: FAIL (time)"
	exit 1
}
cat "$out/time.log"
