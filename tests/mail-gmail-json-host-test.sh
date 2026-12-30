#!/bin/sh
# Builds and runs tests/mail-gmail-json-host-test.c against the reading of
# Gmail's JSON of one message (mailsync/gmail-json.c), with Mail's decoding of
# the header's words.
#
#   sh tests/mail-gmail-json-host-test.sh [OUTDIR]
#
# The last line is `mail-gmail-json: PASS` or `mail-gmail-json: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/mail-gmail-json}
CC=${CC:-cc}
ONLINE=$ROOT/userland/desktop/libonline
MAILER=$ROOT/userland/desktop/mailer

mkdir -p "$OUT" || exit 2
export TMPDIR="$OUT"

# include/libc is searched last: only <sha2.h> is found there.
$CC -std=c11 -D_DEFAULT_SOURCE -g -O2 -Wall -Wextra -Werror \
	-I"$ROOT" -I"$ROOT/apps/keiland/include" -idirafter "$ROOT/include/libc" \
	"$ROOT/tests/mail-gmail-json-host-test.c" \
	"$ROOT/userland/desktop/mailsync/gmail-json.c" \
	"$ROOT/userland/desktop/mailsync/mailbox.c" \
	"$MAILER/mime.c" \
	"$MAILER/code.c" \
	"$MAILER/jis.c" \
	"$ONLINE/db.c" \
	"$ONLINE/json.c" \
	"$ONLINE/sync-core.c" \
	"$ONLINE/queue.c" \
	"$ONLINE/words.c" \
	"$ONLINE/stall.c" \
	"$ONLINE/detail.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	"$ROOT/src/libc/openbsd-sha2.c" \
	-pthread -o "$OUT/mail-gmail-json-host-test" || exit 2

exec timeout 300 "$OUT/mail-gmail-json-host-test"
