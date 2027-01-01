#!/bin/sh
# Builds and runs tests/mailer-imap-host-test.c against Mail's parts for a
# mail server (mailer/tls.c, conn.c, imap.c, smtp.c and the reading of a
# message) and tests/mail-imap-fake.py, after the server's own checks.
#
#   sh tests/mailer-imap-host-test.sh OUTDIR
#
# The last line is "mailer-imap: PASS" or "mailer-imap: FAIL (number)".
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
. "$ROOT/tests/mail-imap-fake.sh"
trap online_fake_stop_all EXIT

mkdir -p "$OUT/shim/crypto" "$OUT/shim/ssl"
# zedBSD's crypto/evp.h brings the error queue's calls with it.
printf '#include <openssl/evp.h>\n#include <openssl/err.h>\n' > "$OUT/shim/crypto/evp.h"
printf '#include <openssl/ssl.h>\n' > "$OUT/shim/ssl/ssl.h"

MAIL="$ROOT/userland/desktop/mailer"
PLATFORM="$ROOT/userland/desktop/libkeiland/platform"
FLAGS="-std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -I$ROOT -I$ROOT/apps/keiland/include -I$OUT/shim -DIMAP_ICLOUD_HOST=\"127.0.0.1\""

# shellcheck disable=SC2086
"$CC" $FLAGS -pthread \
	"$ROOT/tests/mailer-imap-host-test.c" \
	"$MAIL/tls.c" \
	"$MAIL/conn.c" \
	"$MAIL/imap.c" \
	"$MAIL/smtp.c" \
	"$MAIL/mime.c" \
	"$MAIL/jis.c" \
	"$MAIL/structure.c" \
	"$MAIL/compose.c" \
	"$MAIL/code.c" \
	"$PLATFORM/thread-posix.c" \
	"$PLATFORM/socket-posix.c" \
	-o "$OUT/mailer-imap" -lssl -lcrypto

RUN=$(mktemp -d "$OUT/run.XXXXXX")
mkdir -p "$RUN/certs"
online_fake_certs "$RUN/certs"

printf '{"folders":[]}\n' > "$RUN/data.json"
mail_imap_fake_start "$ROOT" "$RUN/certs" "$RUN/server" "$RUN/data.json"

failed=0
if ! timeout 120 /usr/bin/python3 -I "$ROOT/tests/mail-imap-fake.py" --self-test \
	--cert "$RUN/certs/server.pem" --key "$RUN/certs/server.key" > "$RUN/self-test.log" 2>&1; then
	echo "server self-test failed"
	failed=$((failed + 1))
fi
cat "$RUN/self-test.log"

if ! timeout 120 "$OUT/mailer-imap" "$RUN/certs/ca.pem" \
	"$(mail_imap_fake_port "$RUN/server" imaps)" "$(mail_imap_fake_port "$RUN/server" imap)" \
	"$(mail_imap_fake_port "$RUN/server" smtps)" "$(mail_imap_fake_port "$RUN/server" submission)" \
	"$(mail_imap_fake_port "$RUN/server" control)" "$RUN/transcript.log" > "$RUN/run.log" 2>&1; then
	echo "mailer imap host test failed"
	failed=$((failed + 1))
fi
cat "$RUN/run.log"

if grep -q 'PASSWORD_SENTINEL_71' "$RUN/self-test.log" "$RUN/run.log" "$RUN/server/server.log" "$RUN/transcript.log"; then
	echo "log confidentiality check failed"
	failed=$((failed + 1))
fi

if [ "$failed" -ne 0 ]; then
	echo "mailer-imap: FAIL ($failed)"
	exit 1
fi
echo "mailer-imap: PASS"
