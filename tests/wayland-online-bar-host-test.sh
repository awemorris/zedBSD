#!/bin/sh
# Builds and runs the host check of userland/desktop/wayland/online-bar.c
# and status-panel.c Cloud Storage integration under ASan+UBSan.
#
#   sh tests/wayland-online-bar-host-test.sh OUTDIR
#
# The last line is "online-bar: PASS" or "online-bar: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
if [ $# -ne 1 ]; then
	echo "usage: $0 OUTDIR" >&2
	exit 2
fi
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=$1
CC=${CC:-cc}
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
export TMPDIR="$OUT"
cd "$ROOT"

HOME_DIR=$OUT/h
mkdir -p "$HOME_DIR/.local/share/keiland/cloud"
if [ ${#HOME_DIR} -gt 65 ]; then
	echo "OUTDIR is too long for Unix socket paths: $OUT" >&2
	exit 2
fi

WAYLAND=userland/desktop/wayland
BACKEND=$WAYLAND/backend/zedbsd
ONLINE=userland/desktop/libonline
CFLAGS="-std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fno-sanitize-recover=all -fsanitize=address,undefined -pthread -I. -I$WAYLAND -Iapps/keiland/include"
failures=0

$CC $CFLAGS \
	-include tests/accountd-peer-host.h \
	tests/wayland-online-bar-host-test.c \
	"$WAYLAND/online-bar.c" \
	"$WAYLAND/cloud-words.c" \
	"$WAYLAND/status-panel.c" \
	"$WAYLAND/status-frame.c" \
	"$WAYLAND/status-input.c" \
	"$WAYLAND/status-draw.c" \
	"$WAYLAND/status-rules.c" \
	"$WAYLAND/status-top.c" \
	"$WAYLAND/online-daemons.c" \
	"$WAYLAND/icons.c" \
	"$BACKEND/online-zedbsd.c" \
	"$ONLINE/control.c" \
	"$ONLINE/json.c" \
	"$ONLINE/detail.c" \
	userland/desktop/mediastorage/json.c \
	-lm -o "$OUT/online-bar-test"

if ! HOME="$HOME_DIR" timeout 60 "$OUT/online-bar-test" "$OUT" > "$OUT/run.log" 2>&1; then
	failures=$((failures + 1))
fi
cat "$OUT/run.log"
if grep -q -E 'WARNING: AddressSanitizer|ERROR: AddressSanitizer|ERROR: LeakSanitizer|runtime error:' "$OUT/run.log"; then
	echo "a sanitizer reported (see $OUT/run.log)"
	failures=$((failures + 1))
fi

if [ "$failures" -ne 0 ]; then
	echo "online-bar: FAIL ($failures)"
	exit 1
fi
echo "online-bar: PASS"
