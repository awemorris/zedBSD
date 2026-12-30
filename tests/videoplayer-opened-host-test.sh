#!/bin/sh
# Checks what Video Player does once a file opened (vp_title and vp_opened cut
# out of main.c): the window's title and the recent files.
# Last line: videoplayer-opened-host-test: PASS or FAIL.
#   [PLAYER=dir of the player's sources] sh tests/videoplayer-opened-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/videoplayer-opened}
PLAYER=${PLAYER:-$ROOT/userland/desktop/videoplayer}
CC=${CC:-cc}
mkdir -p "$WORK/movies" "$WORK/inc/keiland" || exit 1
cp "$ROOT"/include/libc/keiland/keiland*.h "$WORK/inc/keiland/" || exit 1

# The application's name and the functions.
awk '
	/^#define[[:space:]]+VP_APPLICATION[[:space:]]/ { print }
	/^vp_title\($/ || /^vp_opened\($/ { print "static void"; on = 1 }
	on { print }
	on && /^}/ { on = 0 }
' "$PLAYER/main.c" >"$WORK/vp-opened.inc"

if ! grep -q "^vp_opened(" "$WORK/vp-opened.inc"; then
	echo "videoplayer-opened-host-test: FAIL (extract)"
	exit 1
fi

if ! "$CC" -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$WORK" -I"$WORK/inc" -I"$ROOT" "$ROOT/tests/videoplayer-opened-host-test.c" \
    "$ROOT/userland/desktop/libkeiland/translate.c" \
    -o "$WORK/test"; then
	echo "videoplayer-opened-host-test: FAIL (build)"
	exit 1
fi

: >"$WORK/movies/film.mp4"
cd "$WORK" && timeout 60 ./test
