#!/bin/sh
# Builds and runs tests/photos-cache-host-test.c, the thumbnails Photos keeps
# (userland/desktop/photos/thumbs.c), under ASan and UBSan.
#
#   sh tests/photos-cache-host-test.sh [OUTDIR]
#
# The last line is `photos-cache-host-test: PASS` or FAIL; exits 2 if it
# cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/photos-cache-host-test}
CC=${CC:-cc}

cd "$ROOT" || exit 2
mkdir -p "$OUT" || exit 2
cache=$(mktemp -d "$OUT/cache-XXXXXX") || exit 2
U=userland/desktop
timeout 120 "$CC" -std=gnu11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wdeclaration-after-statement \
	-Wno-format-truncation -fsanitize=address,undefined -fno-sanitize-recover=all \
	-Iapps/keiland/include -I. -I$U/photos -I$U/libkeiland \
	tests/photos-cache-host-test.c $U/libkeiland/ui/canvas.c $U/libkeiland/platform/thread-posix.c \
	-o "$OUT/photos-cache-host-test" -lm -lpthread || exit 2
if timeout 120 "$OUT/photos-cache-host-test" "$cache"; then
	echo "photos-cache-host-test: PASS"
else
	echo "photos-cache-host-test: FAIL"
	exit 1
fi
