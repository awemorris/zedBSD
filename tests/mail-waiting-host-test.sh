#!/bin/sh
# Builds and runs tests/mail-waiting-host-test.c against the waiting changes
# and the marks of Mail's account table (mailsync/waiting.c).
#
#   sh tests/mail-waiting-host-test.sh [OUTDIR]
#
# The last line is `mail-waiting: PASS` or `mail-waiting: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/mail-waiting}
CC=${CC:-cc}
ONLINE=$ROOT/userland/desktop/libonline

mkdir -p "$OUT" || exit 2
export TMPDIR="$OUT"

# include/libc is searched last: only <sha2.h> is found there.
$CC -std=c11 -D_DEFAULT_SOURCE -g -O2 -Wall -Wextra -Werror \
	-I"$ROOT" -idirafter "$ROOT/include/libc" \
	"$ROOT/tests/mail-waiting-host-test.c" \
	"$ROOT/userland/desktop/mailsync/mailbox.c" \
	"$ROOT/userland/desktop/mailsync/waiting.c" \
	"$ONLINE/db.c" \
	"$ONLINE/json.c" \
	"$ONLINE/sync-core.c" \
	"$ONLINE/queue.c" \
	"$ONLINE/words.c" \
	"$ONLINE/stall.c" \
	"$ONLINE/detail.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	"$ROOT/src/libc/openbsd-sha2.c" \
	-pthread -o "$OUT/mail-waiting-host-test" || exit 2

exec timeout 300 "$OUT/mail-waiting-host-test" "$OUT"
