#!/bin/sh
# Builds and runs the host check of who is heard telling of new mail
# (userland/desktop/wayland/mail-shell.c, with the daemon starter and the
# lent connections of online-daemons.c and client-lend.c) under ASan+UBSan.
#
#   sh tests/wayland-mail-sender-host-test.sh OUTDIR
#
# The last line is "mail-sender: PASS" or "mail-sender: FAIL (number)".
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

WAYLAND=userland/desktop/wayland
CFLAGS="-std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fno-sanitize-recover=all -fsanitize=address,undefined -I. -I$WAYLAND -Iapps/keiland/include"
failures=0

$CC $CFLAGS -Wl,--wrap=kill \
	tests/wayland-mail-sender-host-test.c \
	"$WAYLAND/mail-shell.c" "$WAYLAND/online-daemons.c" "$WAYLAND/client-lend.c" \
	-o "$OUT/mail-sender-test"

if ! timeout 60 "$OUT/mail-sender-test" "$OUT" > "$OUT/run.log" 2>&1; then
	failures=$((failures + 1))
fi
cat "$OUT/run.log"
if grep -q -E 'WARNING: AddressSanitizer|ERROR: AddressSanitizer|ERROR: LeakSanitizer|runtime error:' "$OUT/run.log"; then
	echo "a sanitizer reported (see $OUT/run.log)"
	failures=$((failures + 1))
fi

if [ "$failures" -ne 0 ]; then
	echo "mail-sender: FAIL ($failures)"
	exit 1
fi
echo "mail-sender: PASS"
