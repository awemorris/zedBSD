#!/bin/sh
# Builds and runs tests/cloud-onedrive-host-test.c under ASan+UBSan against
# userland/desktop/cloudsync/onedrive.c, cloudsync engine/account/store/tree/
# order/item/ranges/hash/names, libonline, accountd-fake, and
# tests/online-fake/{server.py,graph_drive.py}.
#
#   sh tests/cloud-onedrive-host-test.sh OUTDIR
#
# The last line is "cloud-onedrive: PASS" or "cloud-onedrive: FAIL (number)".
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
CLOUD="$ROOT/userland/desktop/cloudsync"
COMMON_FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fno-sanitize-recover=all -I$ROOT -I$ROOT/apps/keiland/include -I$OUT/shim"
ASAN_FLAGS="$COMMON_FLAGS -fsanitize=address,undefined"

"$CC" $ASAN_FLAGS -D_GNU_SOURCE -c "$KEILAND/platform/platform-posix.c" -o "$OUT/platform-posix-asan.o"
"$CC" $ASAN_FLAGS -D_GNU_SOURCE -c "$KEILAND/online-account/connection.c" -o "$OUT/connection-asan.o"

# shellcheck disable=SC2086
"$CC" $ASAN_FLAGS -pthread \
	"$ROOT/tests/cloud-onedrive-host-test.c" \
	"$CLOUD/onedrive.c" \
	"$CLOUD/onedrive-write.c" \
	"$CLOUD/upload.c" \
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
	"$KEILAND/online-account/online-account.c" "$OUT/connection-asan.o" \
	"$KEILAND/online-account/answer.c" "$KEILAND/online-account/secret.c" \
	"$ROOT/userland/desktop/accountd/protocol.c" "$OUT/platform-posix-asan.o" \
	-o "$OUT/cloud-onedrive-asan" -lssl -lcrypto

RUN=$(mktemp -d "$OUT/run.XXXXXX")
mkdir -p "$RUN/certs" "$RUN/work"
online_fake_certs "$RUN/certs"

cat > "$RUN/data.json" <<'EOF'
{"items":[]}
EOF

cat > "$RUN/accounts.txt" <<'EOF'
11111111111111111111111111111111	1	4	0	user@example.com	OneDriveUser	OD_TOK_SECRET_SENTINEL_91	3600
EOF

online_fake_start_accountd "$OUT/accountd-fake" "$RUN/acct.sock" "$RUN/accounts.txt"
online_fake_start_server "$ROOT" "$RUN/certs/server.pem" "$RUN/certs/server.key" \
	"$RUN/svc.port" "$RUN/svc.ctrl" "graph_drive" "$RUN/data.json" "$RUN/server.log"

SVC_PORT=$(online_fake_wait_file "$RUN/svc.port")
CTRL_PORT=$(online_fake_wait_file "$RUN/svc.ctrl")

failed=0
if ! timeout 600 env KL_ACCOUNTD_SOCKET="$RUN/acct.sock" \
	"$OUT/cloud-onedrive-asan" "$RUN/work" "$RUN/certs/ca.pem" "$SVC_PORT" "$CTRL_PORT" \
	> "$OUT/run.log" 2>&1; then
	echo "onedrive host test failed"
	failed=$((failed + 1))
fi
cat "$OUT/run.log"

if grep -q -E 'WARNING: ThreadSanitizer|ERROR: AddressSanitizer|ERROR: LeakSanitizer|runtime error:' "$OUT/run.log"; then
	echo "sanitizer report detected"
	failed=$((failed + 1))
fi

if grep -q -E 'OD_TOK_SECRET_SENTINEL_91|SECRET_OD_NAME_88|SECRET_OD_ID_77|https://localhost|https://127\.0\.0\.1|example\.invalid' "$OUT/run.log"; then
	echo "log confidentiality check failed"
	failed=$((failed + 1))
fi

if [ "$failed" -ne 0 ]; then
	echo "cloud-onedrive: FAIL ($failed)"
	exit 1
fi
echo "cloud-onedrive: PASS"
