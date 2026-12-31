#!/bin/sh
# Builds and runs tests/photos-zoom-host-test.c, the zoom of Photos' photo
# shown whole (userland/desktop/photos/zoom.c) and the glide of a zoomed one
# under a finger (pan.c, with libkeiland's scroller), under ASan and UBSan.
#
#   sh tests/photos-zoom-host-test.sh [OUTDIR]
#
# The last line is `photos-zoom-host-test: PASS` or FAIL; exits 2 if it
# cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/photos-zoom-host-test}
CC=${CC:-cc}

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2

cd "$ROOT" || exit 2
U=userland/desktop
timeout 120 "$CC" -std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror -Wdeclaration-after-statement \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$OUT/inc" -I. -I$U/photos -I$U/libkeiland \
	tests/photos-zoom-host-test.c $U/photos/zoom.c $U/photos/pan.c \
	$U/libkeiland/scroll.c $U/libkeiland/scroll-pad.c \
	-o "$OUT/photos-zoom-host-test" -lm || exit 2
timeout 120 "$OUT/photos-zoom-host-test"
