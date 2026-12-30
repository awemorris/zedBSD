#!/bin/sh
# Builds and runs tests/online-pending-host-test.c, linked with the sources of
# libonline that need neither TLS nor a network library.
#
#   sh tests/online-pending-host-test.sh OUTDIR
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

ONLINE="$ROOT/userland/desktop/libonline"
FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -I$ROOT -I$ROOT/apps/keiland/include -I$OUT/shim"

# shellcheck disable=SC2086
"$CC" $FLAGS -pthread \
	"$ROOT/tests/online-pending-host-test.c" \
	"$ONLINE/db.c" \
	"$ONLINE/json.c" \
	"$ONLINE/words.c" \
	"$ONLINE/stall.c" \
	"$ONLINE/detail.c" \
	"$ONLINE/sync-core.c" \
	"$ONLINE/queue.c" \
	"$ONLINE/pending.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	-o "$OUT/online-pending-test"

RUN=$(mktemp -d "$OUT/run.XXXXXX")
if ! timeout 120 "$OUT/online-pending-test" "$RUN"; then
	echo "online-pending: FAIL"
	exit 1
fi
echo "online-pending: PASS"
