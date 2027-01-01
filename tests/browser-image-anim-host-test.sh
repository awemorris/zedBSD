#!/bin/sh
# Builds tests/browser-image-anim-host-test.c with ASan and UBSan, makes the
# moving pictures, and compares the frames read of them with
# tests/browser-image-anim-frames.txt (each colour component within 3).  The
# headers of the browser's Linux build (build/browser-linux) are used.
# Last line: browser-image-anim-host-test: PASS or FAIL.
#   sh tests/browser-image-anim-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-image-anim}
name=browser-image-anim-host-test
desktop=userland/desktop
image=$desktop/libbrowser/image
[ -d build/browser-linux/include ] || { echo "$name: FAIL (build the Linux browser first)"; exit 1; }
mkdir -p "$work" || exit 1

"${CC:-cc}" -std=gnu17 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
    -Ibuild/browser-linux/include -I. -I$desktop/libbrowser \
    tests/browser-image-anim-host-test.c \
    $image/decode.c $image/mip.c $image/gif.c $image/png.c $image/webp.c $image/anim.c $image/anim-gif.c $image/anim-png.c \
    $desktop/libgif/decode.c $desktop/libgif/lzw.c $desktop/libpng/read.c $desktop/libwebp/*.c userland/base/libz/*.c \
    -lm -lpthread -o "$work/test" || { echo "$name: FAIL (compile)"; exit 1; }
/usr/bin/python3 tests/browser-image-anim-frames.py "$work" || { echo "$name: FAIL (pictures)"; exit 1; }

# The GIF, PNG and WebP files of the expected list, in its order.
files=
for picture in $(awk '$1 ~ /\.(gif|png|webp)$/ { print $1 }' tests/browser-image-anim-frames.txt); do
    files="$files $work/$picture"
done

UBSAN_OPTIONS=halt_on_error=1 "$work/test" $files >"$work/out.txt" || { cat "$work/out.txt"; echo "$name: FAIL (run)"; exit 1; }

/usr/bin/python3 -I - tests/browser-image-anim-frames.txt "$work/out.txt" <<'COMPARE' || { echo "$name: FAIL (see $work/out.txt)"; exit 1; }
import sys

def blocks(path):
    found = []
    keep = False
    for line in open(path):
        if not line.startswith(" "):
            keep = line.split()[0].endswith((".gif", ".png", ".webp"))
        if keep:
            found.append(line.split())
    return found

def same(want, got):
    if len(want) != len(got):
        return False
    for a, b in zip(want, got):
        if "," in a and "," in b:
            parts = list(zip(a.split(","), b.split(",")))
            if len(parts) != 4 or any(abs(int(x) - int(y)) > 3 for x, y in parts):
                return False
        elif a != b:
            return False
    return True

want = blocks(sys.argv[1])
got = blocks(sys.argv[2])
failed = len(want) != len(got)
for a, b in zip(want, got):
    if not same(a, b):
        print("FAIL: expected %s, got %s" % (" ".join(a), " ".join(b)))
        failed = True
if failed:
    print("FAIL: %d lines expected, %d got" % (len(want), len(got)))
    sys.exit(1)
COMPARE
echo "$name: PASS"
