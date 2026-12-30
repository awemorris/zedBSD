#!/bin/sh
# Builds libpdf for the Linux host and runs tests/libpdf-cjk-host-test.c:
# Chinese, Japanese and Korean fonts a PDF does not embed, drawn with the
# desktop's fallback faces.
#   sh tests/libpdf-cjk-host-test.sh [WORK_DIR]
# Set CC to pick the compiler (default: clang).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
tree="$(pwd -P)"
name=libpdf-cjk-host-test
if [ $# -ge 1 ]; then
	out="$1"
else
	out="$tree/build/tmp/libpdf-cjk"
fi
mkdir -p "$out/include/truetype" || { echo "$name: FAIL (mkdir)"; exit 1; }
out="$(cd "$out" && pwd -P)"

make -s -j3 -f apps/browser/linux/Makefile CC="${CC:-clang}" \
	MIKUSCAPE_LINUX_BUILD="$out/linux" "$out/linux/lib/libpdf.so" \
	> "$out/make.log" 2>&1 || { tail -20 "$out/make.log"; echo "$name: FAIL (build libpdf)"; exit 1; }
ln -sfn "$tree/include/libc/truetype/truetype.h" "$out/include/truetype/truetype.h"

${CC:-clang} -std=gnu11 -O1 -g -Wall -Wextra -Werror \
	-I"$out/linux/include" -I"$out/include" \
	tests/libpdf-cjk-host-test.c \
	-L"$out/linux/lib" -lpdf -ltruetype -lm \
	-Wl,-rpath,"$out/linux/lib" -Wl,-rpath-link,"$out/linux/lib" \
	-o "$out/test" || { echo "$name: FAIL (build)"; exit 1; }

vl=userland/desktop/fonts/vl-gothic/VL-Gothic-Regular.ttf
droid=userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf
gothic=userland/desktop/fonts/gothic-a1/GothicA1-Regular.ttf
sans=userland/desktop/fonts/mahora/Mahora-Regular.ttf
"$out/test" "$vl" "$droid" "$gothic" "$sans" || exit 1
"$out/test" "$vl" "$droid" "$gothic" "$sans" --no-hangul || exit 1
"$out/test" "$vl" "$droid" "$gothic" "$sans" --no-fonts || exit 1
