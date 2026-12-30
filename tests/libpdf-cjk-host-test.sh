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

# The national codings: every two-byte string against the browser engine's
# decoder, and counted against Python's codecs.
/usr/bin/python3 -I - "$out" <<'PY' || { echo "$name: FAIL (expected data)"; exit 1; }
import struct
import sys

for codec in ("cp932", "euc_jp", "gbk", "big5hkscs", "cp949"):
    values = []
    for pair in range(65536):
        try:
            text = bytes((pair >> 8, pair & 255)).decode(codec)
        except UnicodeDecodeError:
            text = ""
        values.append(ord(text) if len(text) == 1 else 0)
    with open("%s/%s.bin" % (sys.argv[1], codec), "wb") as file:
        file.write(struct.pack("<65536I", *values))
PY
/usr/bin/python3 -I userland/desktop/libpdf/tools/gen-cjk.py --check || { echo "$name: FAIL (cjk-table.inc)"; exit 1; }
engine=userland/desktop/libbrowser/base
${CC:-clang} -std=gnu17 -O1 -g -Wall -Wextra -Werror \
	-I. -I"$out/linux/include" -Iuserland/desktop/libbrowser \
	tests/libpdf-cjk-codes-host-test.c userland/desktop/libpdf/cjk.c \
	$engine/encoding.c $engine/encoding-table.c $engine/buffer.c $engine/utf.c \
	$engine/unicode.c $engine/unicode-case-table.c \
	-o "$out/codes" || { echo "$name: FAIL (build codes)"; exit 1; }
"$out/codes" "$out" || exit 1

vl=userland/desktop/fonts/vl-gothic/VL-Gothic-Regular.ttf
droid=userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf
gothic=userland/desktop/fonts/gothic-a1/GothicA1-Regular.ttf
sans=userland/desktop/fonts/mahora/Mahora-Regular.ttf
"$out/test" "$vl" "$droid" "$gothic" "$sans" || exit 1
"$out/test" "$vl" "$droid" "$gothic" "$sans" --no-hangul || exit 1
"$out/test" "$vl" "$droid" "$gothic" "$sans" --no-fonts || exit 1
