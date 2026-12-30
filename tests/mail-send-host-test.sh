#!/bin/sh
# Builds and runs tests/mail-send-host-test.c against the rules of sending of
# Mail (mailsync/send.c), with the real table and queue of libonline.
#
#   sh tests/mail-send-host-test.sh [OUTDIR]
#
# The last line is `mail-send: PASS` or `mail-send: FAIL (N)`; exits 2 if it
# cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/mail-send}
CC=${CC:-cc}
ONLINE=$ROOT/userland/desktop/libonline
KEILAND=$ROOT/userland/desktop/libkeiland

mkdir -p "$OUT/shim/crypto" "$OUT/shim/ssl" || exit 2
export TMPDIR="$OUT"
for header in crypto err x509; do
	printf '#include <openssl/%s.h>\n' "$header" > "$OUT/shim/crypto/$header.h"
done
printf '#include <openssl/ssl.h>\n' > "$OUT/shim/ssl/ssl.h"

FLAGS="-std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror -I$ROOT -I$ROOT/apps/keiland/include -I$OUT/shim -DOL_DB_TEST_HOOKS -DOL_QUEUE_TEST_HOOKS -DMAIL_SEND_TEST_HOOKS"

$CC $FLAGS -D_GNU_SOURCE -c "$KEILAND/platform/platform-posix.c" -o "$OUT/platform-posix.o" || exit 2
$CC $FLAGS -D_GNU_SOURCE -c "$KEILAND/online-account/connection.c" -o "$OUT/connection.o" || exit 2

# include/libc is searched last: only <sha2.h> is found there.
# shellcheck disable=SC2086
$CC $FLAGS -idirafter "$ROOT/include/libc" -pthread \
	"$ROOT/tests/mail-send-host-test.c" \
	"$ROOT/userland/desktop/mailsync/send.c" \
	"$ROOT/userland/desktop/mailsync/stage.c" \
	"$ROOT/userland/desktop/mailsync/mailbox.c" \
	"$ROOT/userland/desktop/mailsync/waiting.c" \
	"$ONLINE/db.c" "$ONLINE/json.c" "$ONLINE/words.c" "$ONLINE/stall.c" \
	"$ONLINE/detail.c" "$ONLINE/sync-core.c" "$ONLINE/sync.c" \
	"$ONLINE/queue.c" "$ONLINE/queue-run.c" "$ONLINE/tls.c" \
	"$ONLINE/http.c" "$ONLINE/accounts.c" "$ONLINE/session.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	"$KEILAND/online-account/online-account.c" "$OUT/connection.o" \
	"$KEILAND/online-account/answer.c" "$KEILAND/online-account/secret.c" \
	"$ROOT/userland/desktop/accountd/protocol.c" "$OUT/platform-posix.o" \
	"$ROOT/src/libc/openbsd-sha2.c" \
	-o "$OUT/mail-send-host-test" -lssl -lcrypto || exit 2

# Each run has directories of its own.
RUN=$(mktemp -d "$OUT/run.XXXXXX") || exit 2
exec timeout 600 "$OUT/mail-send-host-test" "$RUN"
