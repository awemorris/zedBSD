#!/bin/sh
# Builds and runs tests/wayland-record-panel-host-test.c, the host test of the
# screen recording's panel and count (userland/desktop/wayland/record-panel.c)
# with the area's rules and the recorder's sizes as they are, the recording and
# the drawing played by the test, with ASan and UBSan.
#
#   sh tests/wayland-record-panel-host-test.sh [WORKDIR]
#
# Nothing is removed: the program and its output stay in WORKDIR (default
# build/tmp/wayland-record-panel).  The last line is
# `wayland-record-panel-host-test: PASS (...)` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-record-panel}
CC=${CC:-cc}
W=$ROOT/userland/desktop/wayland
FLAGS="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -Wno-format-truncation \
-fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT -I$W -I$ROOT/apps/keiland/include"
mkdir -p "$WORK"

if ! $CC $FLAGS "$ROOT/tests/wayland-record-panel-host-test.c" "$W/record-panel.c" "$W/record-area.c" \
    "$ROOT/userland/desktop/recorder/record-wire.c" -o "$WORK/test"; then
	echo "the test DID NOT BUILD"
	echo "wayland-record-panel-host-test: FAIL"
	exit 1
fi

timeout 300 "$WORK/test" > "$WORK/output.txt" 2>&1
status=$?
cat "$WORK/output.txt"
if [ "$status" -ne 0 ]; then
	echo "wayland-record-panel-host-test: FAIL (status $status)"
	exit 1
fi
exit 0
