#!/bin/sh
# Builds and runs tests/online-session-host-test.c against libonline
# (accounts, session, http, tls, json, detail), libkeiland's online-account
# client, tests/accountd-fake.c, and tests/online-fake/server.py + sample.py
# under both ASan+UBSan and TSan, then verifies no secrets, URLs, addresses,
# message bodies or sanitized error texts appeared in any log.
#
#   sh tests/online-session-host-test.sh OUTDIR
#
# Nothing is removed; each run uses a fresh directory under OUTDIR.  The last
# line is "online-session: PASS" or "online-session: FAIL (number)".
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

RUN=$(mktemp -d "$OUT/r.XXXXXX")
mkdir -p "$ROOT/build/tmp"
SOCKDIR=$(mktemp -d "$ROOT/build/tmp/os.XXXXXX")
mkdir -p "$RUN/certs" "$RUN/work-asan" "$RUN/work-tsan"
online_fake_certs "$RUN/certs"

cat > "$RUN/data.json" <<'EOF'
{"items":[{"id":"seed-1","version":1,"title":"BODY_SENTINEL_55","content":"BODY_SENTINEL_55"}]}
EOF

online_fake_start_server "$ROOT" "$RUN/certs/server.pem" "$RUN/certs/server.key" \
	"$RUN/main.port" "$RUN/main.ctrl" "sample" "$RUN/data.json" "$RUN/server-main.log"
MAIN_PORT=$(online_fake_wait_file "$RUN/main.port")
MAIN_CTRL=$(online_fake_wait_file "$RUN/main.ctrl")

online_fake_start_server "$ROOT" "$RUN/certs/server.pem" "$RUN/certs/server.key" \
	"$RUN/other.port" "$RUN/other.ctrl" "sample" "$RUN/data.json" "$RUN/server-other.log"
OTHER_PORT=$(online_fake_wait_file "$RUN/other.port")
OTHER_CTRL=$(online_fake_wait_file "$RUN/other.ctrl")

KEILAND="$ROOT/userland/desktop/libkeiland"
ONLINE="$ROOT/userland/desktop/libonline"
CFLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fno-sanitize-recover=all -I$ROOT -I$ROOT/apps/keiland/include -I$OUT/shim"

failures=0

for sanitizer in address,undefined thread; do
	name=$(echo "$sanitizer" | tr ',' '-')
	dir="$OUT/$name"
	wdir="$RUN/work-$name"
	mkdir -p "$dir" "$wdir"

	$CC $CFLAGS -D_GNU_SOURCE -fsanitize=$sanitizer -c "$KEILAND/platform/platform-posix.c" -o "$dir/platform-posix.o"
	$CC $CFLAGS -D_GNU_SOURCE -fsanitize=$sanitizer -c "$KEILAND/online-account/connection.c" -o "$dir/connection.o"
	$CC $CFLAGS -fsanitize=$sanitizer -pthread \
		"$ROOT/tests/online-session-host-test.c" \
		"$ONLINE/tls.c" "$ONLINE/http.c" "$ONLINE/json.c" "$ONLINE/detail.c" \
		"$ONLINE/accounts.c" "$ONLINE/session.c" \
		"$ROOT/userland/desktop/mediastorage/json.c" \
		"$KEILAND/online-account/online-account.c" "$dir/connection.o" \
		"$KEILAND/online-account/answer.c" "$KEILAND/online-account/secret.c" \
		"$ROOT/userland/desktop/accountd/protocol.c" "$dir/platform-posix.o" \
		-o "$dir/test" -lssl -lcrypto

	echo "== $sanitizer"
	if ! timeout 120 env TSAN_OPTIONS=halt_on_error=0:second_deadlock_stack=1 \
		"$dir/test" "$OUT/accountd-fake" "$SOCKDIR" "$RUN/certs/ca.pem" \
		"$MAIN_PORT" "$MAIN_CTRL" "$OTHER_PORT" "$OTHER_CTRL" > "$dir/run.log" 2>&1; then
		failures=$((failures + 1))
	fi
	cat "$dir/run.log"
	if grep -q -E 'WARNING: ThreadSanitizer|ERROR: AddressSanitizer|ERROR: LeakSanitizer|runtime error:' "$dir/run.log"; then
		echo "a sanitizer reported (see $dir/run.log)"
		failures=$((failures + 1))
	fi
	if grep -q -E 'TOK_SENTINEL|PWD_SENTINEL|ADDR_SENTINEL|QUERY_SENTINEL|BODY_SENTINEL|MSG_SENTINEL|alice@example\.com|alice-imap|https://|/v1/items' "$dir/run.log"; then
		echo "log confidentiality check failed in $dir/run.log"
		failures=$((failures + 1))
	fi
done

if grep -q -E 'TOK_SENTINEL|PWD_SENTINEL|ADDR_SENTINEL|QUERY_SENTINEL|BODY_SENTINEL|MSG_SENTINEL|alice@example\.com|alice-imap' "$RUN"/server-*.log; then
	echo "server log confidentiality check failed"
	failures=$((failures + 1))
fi

if [ "$failures" -ne 0 ]; then
	echo "online-session: FAIL ($failures)"
	exit 1
fi
echo "online-session: PASS"
