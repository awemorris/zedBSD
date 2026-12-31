#!/bin/sh
# Builds and runs tests/wayland-record-host-test.c, the host test of the screen
# recording's states (userland/desktop/wayland/record.c) with a recorder played
# by the test, with ASan and UBSan.
#
#   sh tests/wayland-record-host-test.sh [WORKDIR]
#
# Nothing is removed: the program and its output stay in WORKDIR (default
# build/tmp/wayland-record).  The last line is
# `wayland-record-host-test: PASS (...)` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-record}
CC=${CC:-cc}
W=$ROOT/userland/desktop/wayland
FLAGS="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -Wno-format-truncation \
-fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT -I$W -I$ROOT/apps/keiland/include"
mkdir -p "$WORK"

# The recording's kill and access go to the test's, so no process of the host is signalled.
if ! $CC $FLAGS -Dkill=test_kill -Daccess=test_access -c "$W/record.c" -o "$WORK/record.o" ||
    ! $CC $FLAGS "$ROOT/tests/wayland-record-host-test.c" "$WORK/record.o" \
    "$ROOT/userland/desktop/recorder/record-wire.c" -o "$WORK/test"; then
	echo "the test DID NOT BUILD"
	echo "wayland-record-host-test: FAIL"
	exit 1
fi

timeout 300 "$WORK/test" > "$WORK/output.txt" 2>&1
status=$?
cat "$WORK/output.txt"
if [ "$status" -ne 0 ]; then
	echo "wayland-record-host-test: FAIL (status $status)"
	exit 1
fi
exit 0
