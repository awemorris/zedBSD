#!/bin/sh
# Checks that libmedia's engine comes to the end of a file whose pictures end
# later than the length the file tells, and stops where an edit list ends the
# pictures, under ASan and UBSan.
# Last line: media-engine-end-host-test: PASS or FAIL.
#   sh tests/media-engine-end-host-test.sh [OUT]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tests}
CC=${CC:-cc}
mkdir -p "$OUT" "$ROOT/build/tmp" || exit 1
TMPDIR=${TMPDIR:-$ROOT/build/tmp}
export TMPDIR

# The engine and the system's side of it, with the file and the decoder of the test.
if ! "$CC" -std=c11 -D_POSIX_C_SOURCE=200809L -O1 -g -Wall -Wextra -Werror \
    -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$ROOT" \
    "$ROOT/tests/media-engine-end-host-test.c" \
    "$ROOT/userland/desktop/libmedia/engine.c" \
    "$ROOT/userland/desktop/libmedia/media-os-posix.c" \
    -lpthread -ldl -lm \
    -o "$OUT/media-engine-end-host-test"; then
	echo "media-engine-end-host-test: FAIL (build)"
	exit 1
fi

# Every case plays in real time, a second or so each.
if ! timeout 90 "$OUT/media-engine-end-host-test"; then
	echo "media-engine-end-host-test: FAIL"
	exit 1
fi
echo "media-engine-end-host-test: PASS"
