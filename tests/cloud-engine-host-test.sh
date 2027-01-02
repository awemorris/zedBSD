#!/bin/sh
# Builds and runs tests/cloud-engine-host-test.c under ASan+UBSan and TSan
# against userland/desktop/cloudsync/{account,engine,store,tree,order,item,
# ranges,hash,names}.c and real libonline db/queue/sync/stall/words/detail.
# A third, unsanitized binary runs 2,000 seeds of two machines at work
# (CLOUD_TWO_FIRST and CLOUD_TWO_STEPS pick others).
#
#   sh tests/cloud-engine-host-test.sh OUTDIR
#
# The last line is "cloud-engine: PASS" or "cloud-engine: FAIL (number)".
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
CLOUD="$ROOT/userland/desktop/cloudsync"
COMMON_FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fno-sanitize-recover=all -I$ROOT -I$ROOT/apps/keiland/include -I$OUT/shim"
ASAN_FLAGS="$COMMON_FLAGS -fsanitize=address,undefined"
TSAN_FLAGS="$COMMON_FLAGS -fsanitize=thread -DTSAN_ONLY"
PLAIN_FLAGS="$COMMON_FLAGS -O2"

"$CC" $ASAN_FLAGS -D_GNU_SOURCE -c "$KEILAND/platform/platform-posix.c" -o "$OUT/platform-posix-asan.o"
"$CC" $ASAN_FLAGS -D_GNU_SOURCE -c "$KEILAND/online-account/connection.c" -o "$OUT/connection-asan.o"

# 1. ASan+UBSan binary covering groups 1..13.
# shellcheck disable=SC2086
"$CC" $ASAN_FLAGS -DCL_ENGINE_TEST_HOOKS -DOL_DB_TEST_HOOKS -DCL_STORE_TEST_HOOKS -pthread \
	"$ROOT/tests/cloud-engine-host-test.c" \
	"$ROOT/tests/cloud-remote-model.c" \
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
	-o "$OUT/cloud-engine-asan" -lssl -lcrypto -Wl,--wrap=ol_db_next -Wl,--wrap=cl_item_read

# 2. TSan binary for multi-threaded sender/watch/round concurrency.
"$CC" $TSAN_FLAGS -D_GNU_SOURCE -c "$KEILAND/platform/platform-posix.c" -o "$OUT/platform-posix-tsan.o"
"$CC" $TSAN_FLAGS -D_GNU_SOURCE -c "$KEILAND/online-account/connection.c" -o "$OUT/connection-tsan.o"
# shellcheck disable=SC2086
"$CC" $TSAN_FLAGS -pthread \
	"$ROOT/tests/cloud-engine-host-test.c" \
	"$ROOT/tests/cloud-remote-model.c" \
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
	"$KEILAND/online-account/online-account.c" "$OUT/connection-tsan.o" \
	"$KEILAND/online-account/answer.c" "$KEILAND/online-account/secret.c" \
	"$ROOT/userland/desktop/accountd/protocol.c" "$OUT/platform-posix-tsan.o" \
	-o "$OUT/cloud-engine-tsan" -lssl -lcrypto -Wl,--wrap=ol_db_next -Wl,--wrap=cl_item_read

# 3. Unsanitized binary for the many seeds of the two-machine runs (group 13).
"$CC" $PLAIN_FLAGS -D_GNU_SOURCE -c "$KEILAND/platform/platform-posix.c" -o "$OUT/platform-posix-plain.o"
"$CC" $PLAIN_FLAGS -D_GNU_SOURCE -c "$KEILAND/online-account/connection.c" -o "$OUT/connection-plain.o"
# shellcheck disable=SC2086
"$CC" $PLAIN_FLAGS -DCL_ENGINE_TEST_HOOKS -DOL_DB_TEST_HOOKS -DCL_STORE_TEST_HOOKS -pthread \
	"$ROOT/tests/cloud-engine-host-test.c" \
	"$ROOT/tests/cloud-remote-model.c" \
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
	"$KEILAND/online-account/online-account.c" "$OUT/connection-plain.o" \
	"$KEILAND/online-account/answer.c" "$KEILAND/online-account/secret.c" \
	"$ROOT/userland/desktop/accountd/protocol.c" "$OUT/platform-posix-plain.o" \
	-o "$OUT/cloud-engine-plain" -lssl -lcrypto -Wl,--wrap=ol_db_next -Wl,--wrap=cl_item_read

RUN=$(mktemp -d "$OUT/run.XXXXXX")
failed=0

if ! timeout 120 "$OUT/cloud-engine-asan" all "$RUN/asan"; then
	echo "asan: failed"
	failed=$((failed + 1))
fi

if ! timeout 120 env TSAN_OPTIONS=halt_on_error=0:second_deadlock_stack=1 \
	"$OUT/cloud-engine-tsan" tsan "$RUN/tsan" > "$OUT/tsan.log" 2>&1; then
	echo "tsan: failed"
	cat "$OUT/tsan.log"
	failed=$((failed + 1))
fi
cat "$OUT/tsan.log"
if grep -q -E 'WARNING: ThreadSanitizer|ERROR: AddressSanitizer|ERROR: LeakSanitizer|runtime error:' "$OUT/tsan.log"; then
	echo "tsan sanitizer report detected"
	failed=$((failed + 1))
fi

if ! CLOUD_TWO_SEEDS=2000 timeout 900 "$OUT/cloud-engine-plain" two "$RUN/two"; then
	echo "two_machines: failed"
	failed=$((failed + 1))
fi

if [ "$failed" -ne 0 ]; then
	echo "cloud-engine: FAIL ($failed)"
	exit 1
fi
echo "cloud-engine: PASS"
