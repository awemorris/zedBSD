#!/bin/sh
# Builds and runs tests/online-keep-host-test.c against libonline/keep.c under
# ASan+UBSan, verifying both a CORE-only link (without tls.c/OpenSSL) and the
# full feature suite including cancellation, 10,000 files, deep trees, 1 GiB
# sparse file, ENOSPC fault injection at every write point, and read-back EIO.
#
#   sh tests/online-keep-host-test.sh OUTDIR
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
CFLAGS="-std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fno-sanitize-recover=all -fsanitize=address,undefined -I$ROOT -I$OUT/shim"

# 1. CORE-only link check (no tls.c, libssl or libcrypto).
"$CC" $CFLAGS -DOL_CORE_LINK_CHECK \
	"$ROOT/tests/online-keep-host-test.c" \
	"$ONLINE/keep.c" \
	-o "$OUT/online-keep-core"

# 2. Full ASan+UBSan test binary with OL_KEEP_TEST_HOOKS and ol_cancel from tls.c.
"$CC" $CFLAGS -DOL_KEEP_TEST_HOOKS -pthread \
	"$ROOT/tests/online-keep-host-test.c" \
	"$ONLINE/keep.c" \
	"$ONLINE/tls.c" \
	-o "$OUT/online-keep-full" -lssl -lcrypto

RUN=$(mktemp -d "$OUT/run.XXXXXX")
failed=0

if ! timeout 60 "$OUT/online-keep-core" core "$RUN/core" > "$OUT/core.log" 2>&1; then
	echo "core_only: failed"
	cat "$OUT/core.log"
	failed=$((failed + 1))
fi
cat "$OUT/core.log"

if ! timeout 120 "$OUT/online-keep-full" all "$RUN/full" > "$OUT/full.log" 2>&1; then
	echo "full: failed"
	cat "$OUT/full.log"
	failed=$((failed + 1))
fi
cat "$OUT/full.log"

if grep -q -E 'ERROR: AddressSanitizer|ERROR: LeakSanitizer|runtime error:' "$OUT/core.log" "$OUT/full.log"; then
	echo "sanitizer report detected"
	failed=$((failed + 1))
fi

if [ "$failed" -ne 0 ]; then
	echo "online-keep: FAIL ($failed)"
	exit 1
fi
echo "online-keep: PASS"
