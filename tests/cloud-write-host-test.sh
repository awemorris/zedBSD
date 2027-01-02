#!/bin/sh
# Builds and runs tests/cloud-write-host-test.c (the writing side of
# cloudsync's mount) against userland/desktop/cloudsync and real libonline.
#
#   sh tests/cloud-write-host-test.sh OUTDIR
#
# The last line is "cloud-write: PASS" or "cloud-write: FAIL".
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
for header in crypto err x509 evp; do
	printf '#include <openssl/%s.h>\n' "$header" > "$OUT/shim/crypto/$header.h"
done
printf '#include <openssl/ssl.h>\n' > "$OUT/shim/ssl/ssl.h"
mkdir -p "$OUT/shim/uapi"
printf '#include <sys/ioctl.h>\n' > "$OUT/shim/uapi/ioctl.h"
printf '#include "%s/include/uapi/userfs.h"\n' "$ROOT" > "$OUT/shim/uapi/userfs.h"

KEILAND="$ROOT/userland/desktop/libkeiland"
ONLINE="$ROOT/userland/desktop/libonline"
CLOUD="$ROOT/userland/desktop/cloudsync"
FLAGS="-std=c11 -D_DEFAULT_SOURCE -O2 -g -Wall -Wextra -Werror -I$ROOT -I$ROOT/apps/keiland/include -I$OUT/shim"

"$CC" $FLAGS -D_GNU_SOURCE -c "$KEILAND/platform/platform-posix.c" -o "$OUT/platform-posix.o"
"$CC" $FLAGS -D_GNU_SOURCE -c "$KEILAND/online-account/connection.c" -o "$OUT/connection.o"
# shellcheck disable=SC2086
"$CC" $FLAGS -DCL_STORE_TEST_HOOKS -DCL_ENGINE_TEST_HOOKS -DCL_MOUNT_TEST_HOOKS -pthread \
	"$ROOT/tests/cloud-write-host-test.c" \
	"$ROOT/tests/cloud-remote-model.c" \
	"$ROOT/tests/cloud-kernel-fake.c" \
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
	"$CLOUD/digest.c" \
	"$CLOUD/fetch.c" "$CLOUD/mount-read.c" "$CLOUD/mount-write.c" "$CLOUD/numbers.c" \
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
	"$KEILAND/online-account/online-account.c" "$OUT/connection.o" \
	"$KEILAND/online-account/answer.c" "$KEILAND/online-account/secret.c" \
	"$ROOT/userland/desktop/accountd/protocol.c" "$OUT/platform-posix.o" \
	-o "$OUT/cloud-write" -lssl -lcrypto

RUN=$(mktemp -d "$OUT/run.XXXXXX")
if ! timeout 900 "$OUT/cloud-write" "$RUN/files"; then
	echo "cloud-write: FAIL"
	exit 1
fi
