#!/bin/sh
# Host test of the sound formats of the AVI reader (see the .c file).
#
#   sh tests/mediafile-avi-sound-host-test.sh [WORKDIR]
#
# The last line is `mediafile-avi-sound: PASS` or a failure.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/mediafile-avi-sound}
mkdir -p "$WORK" || exit 2
CC=${CC:-cc}
$CC -std=gnu99 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I"$ROOT" \
    "$ROOT/tests/mediafile-avi-sound-host-test.c" "$ROOT"/userland/desktop/mediafile/*.c \
    "$ROOT/userland/desktop/libmedia/media-os-posix.c" "$ROOT/userland/desktop/libmedia/flac/flac-header.c" \
    "$ROOT/userland/desktop/libmedia/mp3/mp3-header.c" -o "$WORK/test" || exit 2
timeout 30 "$WORK/test" "$WORK"
