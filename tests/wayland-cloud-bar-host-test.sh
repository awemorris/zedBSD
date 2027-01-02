#!/bin/sh
# Builds and runs the host check of userland/desktop/wayland/cloud-bar.c (the
# Cloud Storage popup of the system bar) under ASan+UBSan, and checks that the
# popup is listed wherever the Bluetooth popup is.
#
#   sh tests/wayland-cloud-bar-host-test.sh OUTDIR
#
# The last line is "wayland-cloud-bar: PASS" or "wayland-cloud-bar: FAIL (number)".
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
	tests/wayland-cloud-bar-host-test.c \
	"$WAYLAND/cloud-bar.c" \
	"$WAYLAND/cloud-words.c" \
	"$BACKEND/online-zedbsd.c" \
	"$ONLINE/control.c" \
	"$ONLINE/json.c" \
	"$ONLINE/detail.c" \
	"$ONLINE/words.c" \
	userland/desktop/mediastorage/json.c \
	-lm -o "$OUT/cloud-bar-test"

if ! HOME="$HOME_DIR" timeout 180 "$OUT/cloud-bar-test" > "$OUT/run.log" 2>&1; then
	failures=$((failures + 1))
fi
grep -v '^KWL ' "$OUT/run.log" || true
if grep -q -E 'WARNING: AddressSanitizer|ERROR: AddressSanitizer|ERROR: LeakSanitizer|runtime error:' "$OUT/run.log"; then
	echo "a sanitizer reported (see $OUT/run.log)"
	failures=$((failures + 1))
fi

# No file name, address, folder or reason may reach the compositor's log.
if grep '^KWL ' "$OUT/run.log" | grep -q 'SECRET'; then
	echo "the log names a file, an address, a folder or a reason"
	failures=$((failures + 1))
fi

# The popup is listed wherever the system indicator's popup is.
for file in "$WAYLAND"/*.c; do
	case $file in
	*/status-*.c | */cloud-bar.c) continue ;;
	esac
	for part in is_open dismiss open_output box draw button key motion; do
		# The panel's own uses: the pill's press, a window move's guard, its keys ahead of the menus.
		case "$part ${file##*/}" in
		"button plain-bar.c" | "is_open seat.c" | "key shell.c") continue ;;
		esac
		panel=$(grep -c "kwl_status_panel_$part(" "$file" || true)
		case $part in
		draw)
			cloud=$(grep -c "kwl_cloud_draw_menu(" "$file" || true)
			;;
		box)
			panel=$(grep -c "kwl_status_panel_box\b" "$file" || true)
			cloud=$(grep -c "kwl_cloud_box\b" "$file" || true)
			;;
		*)
			cloud=$(grep -c "kwl_cloud_$part(" "$file" || true)
			;;
		esac
		if [ "$cloud" -lt "$panel" ]; then
			echo "$file: the cloud popup's $part appears $cloud times, the panel's $panel times"
			failures=$((failures + 1))
		fi
	done
done

if [ "$failures" -ne 0 ]; then
	echo "wayland-cloud-bar: FAIL ($failures)"
	exit 1
fi
echo "wayland-cloud-bar: PASS"
