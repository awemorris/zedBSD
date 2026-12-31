#!/bin/sh
# Builds and runs tests/mail-tidy-host-test.c against the daily removal of
# Mail's account table (mailsync/tidy.c), with the real table and queue of
# libonline; once as it is built, and once with a cap of 200 messages.
#
#   sh tests/mail-tidy-host-test.sh [OUTDIR]
#
# The last line is `mail-tidy: PASS` or `mail-tidy: FAIL (N)`; exits 2 if it
# cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/mail-tidy}
CC=${CC:-cc}
ONLINE=$ROOT/userland/desktop/libonline
MAILSYNC=$ROOT/userland/desktop/mailsync

mkdir -p "$OUT" || exit 2
export TMPDIR="$OUT"

FLAGS="-std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror -I$ROOT -DOL_DB_TEST_HOOKS -DMAIL_TIDY_TEST_HOOKS"

# Only the table, the queue and Mail's records: nothing that speaks to a
# service is linked.  include/libc is searched last: only <sha2.h> is there.
build() {
	# shellcheck disable=SC2086
	$CC $FLAGS -idirafter "$ROOT/include/libc" -pthread "$@" \
		"$ROOT/tests/mail-tidy-host-test.c" \
		"$MAILSYNC/tidy.c" "$MAILSYNC/mailbox.c" "$MAILSYNC/waiting.c" \
		"$MAILSYNC/draft.c" "$MAILSYNC/stage.c" \
		"$ONLINE/db.c" "$ONLINE/json.c" "$ONLINE/words.c" "$ONLINE/stall.c" \
		"$ONLINE/detail.c" "$ONLINE/sync-core.c" "$ONLINE/queue.c" \
		"$ONLINE/queue-run.c" \
		"$ROOT/userland/desktop/mediastorage/json.c" \
		"$ROOT/src/libc/openbsd-sha2.c"
}

build -o "$OUT/mail-tidy-host-test" || exit 2
build -DMAIL_KEEP_MOST=200U -o "$OUT/mail-tidy-cap-host-test" || exit 2

# Each run has directories of its own.
RUN=$(mktemp -d "$OUT/run.XXXXXX") || exit 2
timeout 300 "$OUT/mail-tidy-cap-host-test" "$RUN" > "$RUN/cap.log" 2>&1
cap=$?
if [ "$cap" -ne 0 ]; then
	cat "$RUN/cap.log"
	echo "mail-tidy: FAIL (cap)"
	exit 1
fi
exec timeout 600 "$OUT/mail-tidy-host-test" "$RUN"
