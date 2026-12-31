#!/bin/sh
# Builds and runs tests/mailer-account-read-host-test.c against the reading
# Mail's window does of an account the resident keeps (mailer/account-read.c).
#
#   sh tests/mailer-account-read-host-test.sh [OUTDIR]
#
# The last line is `mailer-account-read: PASS` or
# `mailer-account-read: FAIL (N)`; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/account-read}
CC=${CC:-cc}
ONLINE=$ROOT/userland/desktop/libonline
MAILER=$ROOT/userland/desktop/mailer
MAILSYNC=$ROOT/userland/desktop/mailsync

mkdir -p "$OUT" || exit 2
OUT=$(cd "$OUT" && pwd)
export TMPDIR="$OUT"

# include/libc is searched last: only <sha2.h> is found there.
$CC -std=c11 -D_DEFAULT_SOURCE -g -O2 -Wall -Wextra -Werror \
	-I"$ROOT" -idirafter "$ROOT/include/libc" \
	"$ROOT/tests/mailer-account-read-host-test.c" \
	"$MAILER/account-read.c" \
	"$MAILER/mime.c" \
	"$MAILER/jis.c" \
	"$MAILER/code.c" \
	"$MAILSYNC/mailbox.c" \
	"$MAILSYNC/waiting.c" \
	"$MAILSYNC/draft.c" \
	"$MAILSYNC/stage.c" \
	"$ONLINE/db.c" \
	"$ONLINE/json.c" \
	"$ONLINE/sync-core.c" \
	"$ONLINE/sync.c" \
	"$ONLINE/queue.c" \
	"$ONLINE/pending.c" \
	"$ONLINE/words.c" \
	"$ONLINE/stall.c" \
	"$ONLINE/detail.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	"$ROOT/src/libc/openbsd-sha2.c" \
	-pthread -o "$OUT/mailer-account-read-host-test" || exit 2

RUN=$(mktemp -d "$OUT/run.XXXXXX") || exit 2
exec timeout 300 "$OUT/mailer-account-read-host-test" "$RUN"
