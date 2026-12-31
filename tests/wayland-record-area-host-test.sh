#!/bin/sh
# Builds and runs tests/wayland-record-area-host-test.c, the host test of the
# rectangle of a screen recording of a part of the display
# (userland/desktop/wayland/record-area.c), with ASan and UBSan.
#
#   sh tests/wayland-record-area-host-test.sh [WORKDIR]
#
# Nothing is removed: the program and its output stay in WORKDIR (default
# build/tmp/wayland-record-area).  The last line is
# `wayland-record-area-host-test: PASS (...)` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-record-area}
CC=${CC:-cc}
W=$ROOT/userland/desktop/wayland
FLAGS="-std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT -I$W"
mkdir -p "$WORK"

if ! $CC $FLAGS "$ROOT/tests/wayland-record-area-host-test.c" "$W/record-area.c" -o "$WORK/test"; then
	echo "the test DID NOT BUILD"
	echo "wayland-record-area-host-test: FAIL"
	exit 1
fi

timeout 300 "$WORK/test" > "$WORK/output.txt" 2>&1
status=$?
cat "$WORK/output.txt"
if [ "$status" -ne 0 ]; then
	echo "wayland-record-area-host-test: FAIL (status $status)"
	exit 1
fi
exit 0
