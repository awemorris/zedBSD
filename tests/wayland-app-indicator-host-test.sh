#!/bin/sh
# Builds and runs the host checks of the application indicators the
# compositor keeps (userland/desktop/wayland/app-indicator.c), with the real
# objects (objects.c) and the notifications' text cleaning (notify.c) and the
# rest of the compositor faked, with ASan and UBSan.
#
#   sh tests/wayland-app-indicator-host-test.sh [OUTDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-cc}

mkdir -p "$ROOT/build/tmp"
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir -p "$WORK"
else
	WORK=$(mktemp -d "$ROOT/build/tmp/wayland-app-indicator.XXXXXX")
fi

cd "$ROOT"

$CC -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -pthread \
    -I. -Iuserland/desktop/wayland -Iapps/keiland/include \
    -no-pie -ffunction-sections -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-app-indicator-host-test.c \
    userland/desktop/wayland/objects.c \
    userland/desktop/wayland/notify.c \
    -lm -o "$WORK/app-indicator"
ASAN_OPTIONS=detect_leaks=0 timeout 60 "$WORK/app-indicator" > "$WORK/app-indicator.log" || {
	grep -E 'FAIL|checks' "$WORK/app-indicator.log" || true
	echo FAIL
	exit 1
}
grep -E 'checks' "$WORK/app-indicator.log"
echo PASS
