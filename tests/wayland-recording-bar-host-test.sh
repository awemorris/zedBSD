#!/bin/sh
# Builds and runs the host check of userland/desktop/wayland/recording-bar.c
# (the system bar's recording mark) and of the recording counts of
# backend/zedbsd/audio-zedbsd.c, under ASan+UBSan.
#
#   sh tests/wayland-recording-bar-host-test.sh [OUTDIR]
#
# The last line is "recording-bar: PASS" or "recording-bar: FAIL".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/wayland-recording-bar}
CC=${CC:-cc}
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
export TMPDIR="$OUT"
cd "$ROOT"

WAYLAND=userland/desktop/wayland
BACKEND=$WAYLAND/backend/zedbsd

$CC -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fno-sanitize-recover=all -fsanitize=address,undefined -pthread \
	-I. -I$WAYLAND -Iapps/keiland/include \
	-DAUDIO_SOCKET_PATH='"audiod.sock"' \
	tests/wayland-recording-bar-host-test.c \
	"$WAYLAND/recording-bar.c" \
	"$WAYLAND/plane.c" \
	"$BACKEND/audio-zedbsd.c" \
	"$BACKEND/daemon-link-zedbsd.c" \
	-o "$OUT/recording-bar-test"

if timeout 60 "$OUT/recording-bar-test" "$OUT"; then
	echo "recording-bar: PASS"
else
	echo "recording-bar: FAIL"
	exit 1
fi
