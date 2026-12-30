#!/bin/sh
# Builds and runs tests/wayland-notify-record-host-test.c, the host check of
# the notifications' popup (userland/desktop/wayland/notify-popup.c, with
# notify.c and notify-flow.c) while the screen is recorded, with ASan and
# UBSan.
#
#   sh tests/wayland-notify-record-host-test.sh [WORKDIR]
#
# Nothing is removed: the program stays in WORKDIR (default
# build/tmp/wayland-notify-record).  The last line is
# `wayland-notify-record-host-test: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-notify-record}
CC=${CC:-cc}
W=$ROOT/userland/desktop/wayland
mkdir -p "$WORK"

if ! $CC -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$ROOT" -I"$W" -I"$ROOT/apps/keiland/include" \
	-no-pie -Wl,--unresolved-symbols=ignore-all \
	"$ROOT/tests/wayland-notify-record-host-test.c" \
	"$W/notify.c" "$W/notify-flow.c" \
	-o "$WORK/test"; then
	echo "the test DID NOT BUILD"
	echo "wayland-notify-record-host-test: FAIL"
	exit 1
fi

if timeout 120 "$WORK/test"; then
	echo "wayland-notify-record-host-test: PASS"
else
	echo "wayland-notify-record-host-test: FAIL"
	exit 1
fi
