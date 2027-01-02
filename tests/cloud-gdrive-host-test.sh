#!/bin/sh
# Builds and runs tests/cloud-gdrive-host-test.c under ASan+UBSan and TSan
# against userland/desktop/cloudsync/gdrive.c, cloudsync engine/account/store/
# tree/order/item/ranges/hash/names, real libonline, tests/accountd-fake, and
# tests/online-fake/{server.py,gdrive.py}, then verifies log confidentiality.
#
#   sh tests/cloud-gdrive-host-test.sh OUTDIR
#
# The last line is "cloud-gdrive: PASS" or "cloud-gdrive: FAIL (number)".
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
SOCKDIR=$(mktemp -d "$ROOT/build/tmp/gd.XXXXXX")
mkdir -p "$RUN/certs" "$RUN/work-asan" "$RUN/work-tsan"
online_fake_certs "$RUN/certs"

printf '11111111111111111111111111111111\t3\t7\t0\tADDR_SENTINEL_GD@example.com\tGDUser\tTOK_SENTINEL_GD99\t3600\n' > "$RUN/accounts.txt"
online_fake_start_accountd "$OUT/accountd-fake" "$SOCKDIR/acct.sock" "$RUN/accounts.txt"
export KL_ACCOUNTD_SOCKET="$SOCKDIR/acct.sock"

cat > "$RUN/data.json" <<'EOF'
{"root_id":"0AR","items":[]}
EOF

online_fake_start_server "$ROOT" "$RUN/certs/server.pem" "$RUN/certs/server.key" \
	"$RUN/main.port" "$RUN/main.ctrl" "gdrive" "$RUN/data.json" "$RUN/server-main.log"
MAIN_PORT=$(online_fake_wait_file "$RUN/main.port")
MAIN_CTRL=$(online_fake_wait_file "$RUN/main.ctrl")

online_fake_start_server "$ROOT" "$RUN/certs/server.pem" "$RUN/certs/server.key" \
	"$RUN/other.port" "$RUN/other.ctrl" "gdrive" "$RUN/data.json" "$RUN/server-other.log"
OTHER_PORT=$(online_fake_wait_file "$RUN/other.port")
OTHER_CTRL=$(online_fake_wait_file "$RUN/other.ctrl")

KEILAND="$ROOT/userland/desktop/libkeiland"
ONLINE="$ROOT/userland/desktop/libonline"
CLOUD="$ROOT/userland/desktop/cloudsync"
COMMON_FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fno-sanitize-recover=all -I$ROOT -I$ROOT/apps/keiland/include -I$OUT/shim"

failures=0

for mode_spec in "address,undefined:all:work-asan" "thread:tsan:work-tsan"; do
	sanitizer=$(printf '%s' "$mode_spec" | cut -d: -f1)
	mode=$(printf '%s' "$mode_spec" | cut -d: -f2)
	wsub=$(printf '%s' "$mode_spec" | cut -d: -f3)
	name=$(echo "$sanitizer" | tr ',' '-')
	dir="$OUT/$name"
	mkdir -p "$dir"

	$CC $COMMON_FLAGS -D_GNU_SOURCE -fsanitize=$sanitizer -c "$KEILAND/platform/platform-posix.c" -o "$dir/platform-posix.o"
	$CC $COMMON_FLAGS -D_GNU_SOURCE -fsanitize=$sanitizer -c "$KEILAND/online-account/connection.c" -o "$dir/connection.o"
	$CC $COMMON_FLAGS -fsanitize=$sanitizer -pthread \
		"$ROOT/tests/cloud-gdrive-host-test.c" \
		"$CLOUD/gdrive.c" \
		"$CLOUD/account.c" \
		"$CLOUD/engine.c" \
		"$CLOUD/store.c" \
		"$CLOUD/tree.c" \
		"$CLOUD/arena.c" \
		"$CLOUD/order.c" \
		"$CLOUD/item.c" \
		"$CLOUD/ranges.c" \
		"$CLOUD/hash.c" \
		"$CLOUD/names.c" \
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
		"$KEILAND/online-account/online-account.c" "$dir/connection.o" \
		"$KEILAND/online-account/answer.c" "$KEILAND/online-account/secret.c" \
		"$ROOT/userland/desktop/accountd/protocol.c" "$dir/platform-posix.o" \
		-o "$dir/test" -lssl -lcrypto

	echo "== $sanitizer ($mode)"
	if ! timeout 900 env TSAN_OPTIONS=halt_on_error=0:second_deadlock_stack=1 \
		"$dir/test" "$mode" "$RUN/$wsub" "$RUN/certs/ca.pem" \
		"$MAIN_PORT" "$MAIN_CTRL" "$OTHER_PORT" "$OTHER_CTRL" > "$dir/run.log" 2>&1; then
		failures=$((failures + 1))
	fi
	cat "$dir/run.log"
	if grep -q -E 'WARNING: ThreadSanitizer|ERROR: AddressSanitizer|ERROR: LeakSanitizer|runtime error:' "$dir/run.log"; then
		echo "a sanitizer reported (see $dir/run.log)"
		failures=$((failures + 1))
	fi
	if grep -q -E 'TOK_SENTINEL_GD99|ADDR_SENTINEL_GD|SECRET_NAME_SENTINEL|SECRET_ID_SENTINEL|https://|/drive/v3|upload_id' "$dir/run.log"; then
		echo "log confidentiality check failed in $dir/run.log"
		failures=$((failures + 1))
	fi
done

if grep -q -E 'TOK_SENTINEL_GD99|ADDR_SENTINEL_GD|SECRET_NAME_SENTINEL|SECRET_ID_SENTINEL' "$RUN"/server-*.log; then
	echo "server log confidentiality check failed"
	failures=$((failures + 1))
fi

if [ "$failures" -ne 0 ]; then
	echo "cloud-gdrive: FAIL ($failures)"
	exit 1
fi
echo "cloud-gdrive: PASS"
