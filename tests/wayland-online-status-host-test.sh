#!/bin/sh
# Builds and runs the host check of accounts-zedbsd.c (uses field) against
# accountd-fake and online-zedbsd.c against a minimal ol_control_server, under
# ASan+UBSan and TSan.
#
#   sh tests/wayland-online-status-host-test.sh OUTDIR
#
# The last line is "online-status: PASS" or "online-status: FAIL (number)".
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

sh "$ROOT/tests/accountd-fake.sh" "$OUT" > "$OUT/fake-build.log"

SOCKET=$OUT/acct.sock
HOME_DIR=$OUT/h
mkdir -p "$HOME_DIR"
if [ ${#SOCKET} -gt 100 ] || [ ${#HOME_DIR} -gt 65 ]; then
	echo "OUTDIR is too long for Unix socket paths: $OUT" >&2
	exit 2
fi

WAYLAND=userland/desktop/wayland
BACKEND=$WAYLAND/backend/zedbsd
ONLINE=userland/desktop/libonline
CFLAGS="-std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fno-sanitize-recover=all -I. -I$WAYLAND -Iapps/keiland/include"
failures=0

run() {
	name=$1
	shift
	echo "== $name"
	if ! HOME="$HOME_DIR" timeout 120 env TSAN_OPTIONS=halt_on_error=0 "$@" > "$OUT/$name.log" 2>&1; then
		failures=$((failures + 1))
	fi
	cat "$OUT/$name.log"
	if grep -q -E 'WARNING: ThreadSanitizer|ERROR: AddressSanitizer|ERROR: LeakSanitizer|runtime error:' "$OUT/$name.log"; then
		echo "a sanitizer reported (see $OUT/$name.log)"
		failures=$((failures + 1))
	fi
}

# Compile-check unsupported backend stubs as well.
$CC $CFLAGS -c apps/keiland/linux/backend/unsupported/online-unsupported.c -o "$OUT/online-unsupported-linux.o"
$CC $CFLAGS -c apps/keiland/freebsd/backend/unsupported/online-unsupported.c -o "$OUT/online-unsupported-freebsd.o"

for sanitizer in address,undefined thread; do
	label=status-$(echo "$sanitizer" | tr ',' '-')
	$CC $CFLAGS -fsanitize=$sanitizer -pthread -include tests/accountd-peer-host.h \
		-c "$ONLINE/control.c" -o "$OUT/control-$label.o"
	$CC $CFLAGS -fsanitize=$sanitizer -pthread -DACCOUNTS_SOCKET_PATH="\"$SOCKET\"" \
		tests/wayland-online-status-host-test.c \
		"$BACKEND/accounts-zedbsd.c" "$BACKEND/online-zedbsd.c" "$BACKEND/daemon-link-zedbsd.c" \
		userland/desktop/accountd/protocol.c \
		"$OUT/control-$label.o" "$ONLINE/json.c" "$ONLINE/detail.c" userland/desktop/mediastorage/json.c \
		-o "$OUT/$label"
	run "$label" "$OUT/$label" "$OUT/accountd-fake" "$OUT"
done

if [ "$failures" -ne 0 ]; then
	echo "online-status: FAIL ($failures)"
	exit 1
fi
echo "online-status: PASS"
