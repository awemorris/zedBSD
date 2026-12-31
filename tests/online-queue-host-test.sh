#!/bin/sh
# Builds and runs tests/online-queue-host-test.c under ASan+UBSan and TSan,
# plus a CORE-only link check ensuring LIBONLINE_CORE_SOURCES links with no
# NET/TLS/OpenSSL dependencies.
#
#   sh tests/online-queue-host-test.sh OUTDIR
#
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

mkdir -p "$OUT/shim/crypto" "$OUT/shim/ssl"
for header in crypto err x509; do
	printf '#include <openssl/%s.h>\n' "$header" > "$OUT/shim/crypto/$header.h"
done
printf '#include <openssl/ssl.h>\n' > "$OUT/shim/ssl/ssl.h"

KEILAND="$ROOT/userland/desktop/libkeiland"
ONLINE="$ROOT/userland/desktop/libonline"
COMMON_FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fno-sanitize-recover=all -I$ROOT -I$ROOT/apps/keiland/include -I$OUT/shim"
ASAN_FLAGS="$COMMON_FLAGS -fsanitize=address,undefined"
TSAN_FLAGS="$COMMON_FLAGS -fsanitize=thread"

"$CC" $ASAN_FLAGS -D_GNU_SOURCE -c "$KEILAND/platform/platform-posix.c" -o "$OUT/platform-posix-asan.o"
"$CC" $ASAN_FLAGS -D_GNU_SOURCE -c "$KEILAND/online-account/connection.c" -o "$OUT/connection-asan.o"

# 1. CORE-only link check (no tls.c, http.c, accounts.c, session.c, sync.c, queue-run.c, libssl, libcrypto).
# shellcheck disable=SC2086
"$CC" $ASAN_FLAGS -DOL_CORE_LINK_CHECK -pthread \
	"$ROOT/tests/online-queue-host-test.c" \
	"$ONLINE/db.c" \
	"$ONLINE/json.c" \
	"$ONLINE/words.c" \
	"$ONLINE/stall.c" \
	"$ONLINE/detail.c" \
	"$ONLINE/sync-core.c" \
	"$ONLINE/queue.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	-o "$OUT/online-queue-core-check"

# 2. Full ASan+UBSan binary with OL_DB_TEST_HOOKS and OL_QUEUE_TEST_HOOKS.
# shellcheck disable=SC2086
"$CC" $ASAN_FLAGS -DOL_DB_TEST_HOOKS -DOL_QUEUE_TEST_HOOKS -pthread \
	"$ROOT/tests/online-queue-host-test.c" \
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
	-o "$OUT/online-queue-asan" -lssl -lcrypto

# 3. TSan binary for multi-thread queue_run, W7 and ol_db_watch scenarios.
"$CC" $TSAN_FLAGS -D_GNU_SOURCE -c "$KEILAND/platform/platform-posix.c" -o "$OUT/platform-posix-tsan.o"
"$CC" $TSAN_FLAGS -D_GNU_SOURCE -c "$KEILAND/online-account/connection.c" -o "$OUT/connection-tsan.o"
# shellcheck disable=SC2086
"$CC" $TSAN_FLAGS -pthread \
	"$ROOT/tests/online-queue-host-test.c" \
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
	"$KEILAND/online-account/online-account.c" "$OUT/connection-tsan.o" \
	"$KEILAND/online-account/answer.c" "$KEILAND/online-account/secret.c" \
	"$ROOT/userland/desktop/accountd/protocol.c" "$OUT/platform-posix-tsan.o" \
	-o "$OUT/online-queue-tsan" -lssl -lcrypto

RUN=$(mktemp -d "$OUT/run.XXXXXX")
failed=0

if ! timeout 300 "$OUT/online-queue-core-check" core_only "$RUN/core"; then
	echo "core_only: failed"
	failed=$((failed + 1))
fi

if ! timeout 600 "$OUT/online-queue-asan" all "$RUN/asan"; then
	echo "asan: failed"
	failed=$((failed + 1))
fi

if ! timeout 600 env TSAN_OPTIONS=halt_on_error=0:second_deadlock_stack=1 \
	"$OUT/online-queue-tsan" tsan "$RUN/tsan" > "$OUT/tsan.log" 2>&1; then
	echo "tsan: failed"
	cat "$OUT/tsan.log"
	failed=$((failed + 1))
fi
cat "$OUT/tsan.log"
if grep -q -E 'WARNING: ThreadSanitizer|ERROR: AddressSanitizer|ERROR: LeakSanitizer|runtime error:' "$OUT/tsan.log"; then
	echo "tsan sanitizer report detected"
	failed=$((failed + 1))
fi

if [ "$failed" -ne 0 ]; then
	echo "online-queue: FAIL ($failed)"
	exit 1
fi
echo "online-queue: PASS"
