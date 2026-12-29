#!/bin/sh
# Host test for StratoHAL glyph rendering and outline stroking.
# Usage: sh userland/desktop/libstrato/strato/tests/glyph-test.sh [LINUX_BUILD] [OUT_DIR]

set -eu

linux=${1:-build/linux}
out=${2:-build/tmp/strato-font}
here=$(dirname "$0")
src=userland/desktop/libstrato/strato/src
inc=userland/desktop/libstrato/strato/include
font=userland/desktop/fonts/vl-gothic/VL-Gothic-Regular.ttf

mkdir -p "$out"

cc -std=gnu17 -g -O1 -Wall -Wextra -Werror -DHAL_TARGET_ZEDBSD -DHAL_USE_OWN_FONT \
	-I. -Iapps/keiland/include -I"$linux/include" -I"$inc" -I"$src" \
	-L"$linux/lib" -Wl,-rpath,"$PWD/$linux/lib" \
	"$here/glyph-test.c" "$src/glyph.c" "$src/fontstroke.c" \
	-l:libtruetype.so -l:libz.so -lm -o "$out/glyph-test"

"$out/glyph-test" "$font" "$out"
