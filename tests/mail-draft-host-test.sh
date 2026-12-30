#!/bin/sh
# Builds and runs tests/mail-draft-host-test.c against the drafts of an account
# (mailsync/draft.c), libonline's table and change records, and the writing and
# reading of messages (mailer/compose.c, mime.c), under ASan and UBSan.
#
#   sh tests/mail-draft-host-test.sh [OUTDIR]
#
# The last line is `mail-draft: PASS` or `mail-draft: FAIL (N)`; exits 2 if it
# cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/mail-draft}
case "$OUT" in
	/*) ;;
	*) OUT="$PWD/$OUT" ;;
esac
CC=${CC:-cc}
ONLINE=$ROOT/userland/desktop/libonline
U=$ROOT/userland/desktop

mkdir -p "$OUT/run" "$OUT/inc/truetype" "$OUT/inc/keiland" || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2
export TMPDIR="$OUT"

# include/libc is searched last: only <sha2.h> is found there.
timeout 300 "$CC" -std=c11 -D_GNU_SOURCE -DMB_DRAFT_TEST_HOOKS -g -O1 -Wall -Wextra -Werror \
	-Wno-format-truncation -fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$OUT/inc" -I"$ROOT" -I"$U/mailer" -idirafter "$ROOT/include/libc" \
	"$ROOT/tests/mail-draft-host-test.c" \
	"$U/mailsync/draft.c" "$U/mailsync/waiting.c" "$U/mailsync/mailbox.c" \
	"$U/mailer/compose.c" "$U/mailer/mime.c" "$U/mailer/code.c" "$U/mailer/jis.c" \
	"$ONLINE/db.c" "$ONLINE/json.c" "$ONLINE/sync-core.c" \
	"$ONLINE/queue.c" "$ONLINE/words.c" "$ONLINE/stall.c" "$ONLINE/detail.c" \
	"$U/mediastorage/json.c" "$ROOT/src/libc/openbsd-sha2.c" \
	-pthread -o "$OUT/mail-draft-host-test" || exit 2

# Each run has directories of its own.
RUN=$(mktemp -d "$OUT/run/XXXXXX") || exit 2
exec timeout 600 "$OUT/mail-draft-host-test" "$RUN"
