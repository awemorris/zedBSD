#!/bin/sh
# Builds and runs tests/mail-gmail-send-host-test.c against sending with Mail's
# Gmail adapter (mailsync/gmail-send.c, send.c, change.c), libonline,
# accountd-fake, and tests/online-fake/{server.py,gmail.py}.  The Microsoft
# Graph adapter is linked for the clock of a line (mail_line_now).
#
#   sh tests/mail-gmail-send-host-test.sh OUTDIR
#
# The last line is "mail-gmail-send: PASS" or "mail-gmail-send: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
if [ $# -ne 1 ]; then
	echo "usage: $0 OUTDIR" >&2
	exit 2
fi

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$1"
OUT=$(cd "$1" && pwd -P)
export TMPDIR="$OUT"
CC=${CC:-cc}

. "$ROOT/tests/online-fake.sh"
trap online_fake_stop_all EXIT

sh "$ROOT/tests/accountd-fake.sh" "$OUT" > "$OUT/fake-build.log"

mkdir -p "$OUT/shim/crypto" "$OUT/shim/ssl"
for header in crypto err x509; do
	printf '#include <openssl/%s.h>\n' "$header" > "$OUT/shim/crypto/$header.h"
done
printf '#include <openssl/ssl.h>\n' > "$OUT/shim/ssl/ssl.h"

KEILAND="$ROOT/userland/desktop/libkeiland"
ONLINE="$ROOT/userland/desktop/libonline"
MAIL="$ROOT/userland/desktop/mailsync"
MAILER="$ROOT/userland/desktop/mailer"
FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -I$ROOT -I$ROOT/apps/keiland/include -I$OUT/shim -idirafter $ROOT/include/libc -DOL_QUEUE_TEST_HOOKS -DMAIL_SEND_TEST_HOOKS"

# shellcheck disable=SC2086
"$CC" $FLAGS -D_GNU_SOURCE -c "$KEILAND/platform/platform-posix.c" -o "$OUT/platform-posix.o"
# shellcheck disable=SC2086
"$CC" $FLAGS -D_GNU_SOURCE -c "$KEILAND/online-account/connection.c" -o "$OUT/connection.o"

# include/libc is searched last: only <sha2.h> is found there.
# shellcheck disable=SC2086
"$CC" $FLAGS -pthread \
	"$ROOT/tests/mail-gmail-send-host-test.c" \
	"$MAIL"/gmail*.c \
	"$MAIL/graph.c" \
	"$MAIL/graph-read.c" \
	"$MAIL/graph-fetch.c" \
	"$MAIL/graph-write.c" \
	"$MAIL/graph-send.c" \
	"$MAIL/graph-attach.c" \
	"$MAIL/send.c" \
	"$MAIL/stage.c" \
	"$MAIL/change.c" \
	"$MAIL/graph-json.c" \
	"$MAIL/mailbox.c" \
	"$MAIL/waiting.c" \
	"$MAILER/mime.c" \
	"$MAILER/code.c" \
	"$MAILER/jis.c" \
	"$MAILER/parts.c" \
	"$ONLINE/db.c" \
	"$ONLINE/json.c" \
	"$ONLINE/words.c" \
	"$ONLINE/stall.c" \
	"$ONLINE/detail.c" \
	"$ONLINE/sync-core.c" \
	"$ONLINE/sync.c" \
	"$ONLINE/queue.c" \
	"$ONLINE/queue-run.c" \
	"$ONLINE/tls.c" \
	"$ONLINE/http.c" \
	"$ONLINE/accounts.c" \
	"$ONLINE/session.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	"$ROOT/src/libc/openbsd-sha2.c" \
	"$KEILAND/online-account/online-account.c" "$OUT/connection.o" \
	"$KEILAND/online-account/answer.c" "$KEILAND/online-account/secret.c" \
	"$ROOT/userland/desktop/accountd/protocol.c" "$OUT/platform-posix.o" \
	-o "$OUT/mail-gmail-send" -lssl -lcrypto

RUN=$(mktemp -d "$OUT/run.XXXXXX")
mkdir -p "$RUN/certs" "$RUN/work"
online_fake_certs "$RUN/certs"

cat > "$RUN/data.json" <<'EOF2'
{"labels":[]}
EOF2

cat > "$RUN/accounts.txt" <<'EOF2'
11111111111111111111111111111111	3	1	0	user@example.com	MailUser	GM_TOK_SECRET_SENTINEL_47	3600
EOF2

online_fake_start_accountd "$OUT/accountd-fake" "$RUN/acct.sock" "$RUN/accounts.txt"
online_fake_start_server "$ROOT" "$RUN/certs/server.pem" "$RUN/certs/server.key" \
	"$RUN/svc.port" "$RUN/svc.ctrl" "gmail" "$RUN/data.json" "$RUN/server.log"

SVC_PORT=$(online_fake_wait_file "$RUN/svc.port")
CTRL_PORT=$(online_fake_wait_file "$RUN/svc.ctrl")

failed=0
if ! timeout 900 env KL_ACCOUNTD_SOCKET="$RUN/acct.sock" \
	"$OUT/mail-gmail-send" "$RUN/work" "$RUN/certs/ca.pem" "$SVC_PORT" "$CTRL_PORT" \
	> "$OUT/run.log" 2>&1; then
	echo "mail gmail send host test failed"
	failed=$((failed + 1))
fi
cat "$OUT/run.log"

if grep -q -E 'GM_TOK_SECRET_SENTINEL_47|example\.invalid|https://localhost|https://127\.0\.0\.1' "$OUT/run.log"; then
	echo "log confidentiality check failed"
	failed=$((failed + 1))
fi

if [ "$failed" -ne 0 ]; then
	echo "mail-gmail-send: FAIL ($failed)"
	exit 1
fi
echo "mail-gmail-send: PASS"
