#!/bin/sh
# Builds and runs tests/mail-graph-json-host-test.c against the reading of
# Microsoft Graph's JSON of mail (mailsync/graph-json.c).
#
#   sh tests/mail-graph-json-host-test.sh [OUTDIR]
#
# The last line is `mail-graph-json: PASS` or `mail-graph-json: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/mail-graph-json}
CC=${CC:-cc}
ONLINE=$ROOT/userland/desktop/libonline

mkdir -p "$OUT" || exit 2
export TMPDIR="$OUT"

# include/libc is searched last: only <sha2.h> is found there.
$CC -std=c11 -D_DEFAULT_SOURCE -g -O2 -Wall -Wextra -Werror \
	-I"$ROOT" -idirafter "$ROOT/include/libc" \
	"$ROOT/tests/mail-graph-json-host-test.c" \
	"$ROOT/userland/desktop/mailsync/graph-json.c" \
	"$ROOT/userland/desktop/mailsync/mailbox.c" \
	"$ONLINE/db.c" \
	"$ONLINE/json.c" \
	"$ONLINE/sync-core.c" \
	"$ONLINE/queue.c" \
	"$ONLINE/words.c" \
	"$ONLINE/stall.c" \
	"$ONLINE/detail.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	"$ROOT/src/libc/openbsd-sha2.c" \
	-pthread -o "$OUT/mail-graph-json-host-test" || exit 2

exec timeout 300 "$OUT/mail-graph-json-host-test"
