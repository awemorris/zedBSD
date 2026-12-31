#!/bin/sh
# Builds accountd, tests/accountd-seed.c and tests/accountd-store-host-test.c
# for the host with AddressSanitizer and UndefinedBehaviorSanitizer, and tests
# the store: its users' states, requests and clients.  Each scenario has a
# limit of 60 seconds.
#
#   sh tests/accountd-store-host-test.sh OUTDIR
#
# Nothing is removed; each run works in a new directory under OUTDIR.  The last
# line is "accountd-store: PASS" or "accountd-store: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
if [ $# -ne 1 ]; then
	echo "usage: $0 OUTDIR" >&2
	exit 2
fi
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$1"
# The links under /proc name files without symbolic links.
OUT=$(cd "$1" && pwd -P)
CC=${CC:-cc}

# crypto-openssl.c and libonline include <crypto/*.h> and <ssl/*.h>; on the host they are OpenSSL's own.
mkdir -p "$OUT/shim/crypto" "$OUT/shim/ssl"
for header in core_names crypto err evp hmac kdf params rand x509; do
	printf '#include <openssl/%s.h>\n' "$header" > "$OUT/shim/crypto/$header.h"
done
printf '#include <openssl/ssl.h>\n' > "$OUT/shim/ssl/ssl.h"

# Pick an unbound loopback port so rejected Apple passwords never touch external networks.
CLOSED_PORT=$(/usr/bin/python3 -I -c "import socket; s=socket.socket(); s.bind(('127.0.0.1', 0)); p=s.getsockname()[1]; s.close(); print(p)")

A="$ROOT/userland/desktop/accountd"
FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
# -idirafter: the tree's headers only for <keiland/...>, the host's own for the rest.
INCLUDES="-I$ROOT -I$OUT/shim -idirafter $ROOT/include/libc"
FILES="$A/records.c $A/vault.c $A/key.c $A/protocol.c $ROOT/userland/base/libpasskey/crypto-openssl.c"
OAUTH="$A/refresh.c $A/keep.c $A/https.c $ROOT/userland/desktop/libonline/tls.c $ROOT/userland/desktop/libonline/http.c $A/provider.c $A/oauth.c $A/authorize.c $A/identity.c $A/loopback.c $A/signin.c $A/apple.c $ROOT/userland/desktop/mediastorage/json.c"

# The peer of a socket is asked with SO_PEERCRED on the host, which needs _GNU_SOURCE.
# shellcheck disable=SC2086
"$CC" $FLAGS -D_GNU_SOURCE $INCLUDES -include "$ROOT/tests/accountd-peer-host.h" -c "$A/store.c" -o "$OUT/store.o"
# Short frame limit build for the incomplete-frame timeout scenario.
# shellcheck disable=SC2086
"$CC" $FLAGS -D_GNU_SOURCE -DAC_FRAME_MS=300 $INCLUDES -include "$ROOT/tests/accountd-peer-host.h" -c "$A/store.c" -o "$OUT/store-short.o"
# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES "-DAC_TEST_PORT=${CLOSED_PORT}U" "-DAC_TEST_IMAP_PORT=${CLOSED_PORT}U" \
	-c "$ROOT/tests/accountd-test-table.c" -o "$OUT/test-table.o"
# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES "$A/main.c" "$A/privsep.c" "$OUT/store.o" "$A/state.c" "$A/ops.c" "$A/worker.c" $OAUTH "$OUT/test-table.o" $FILES \
	-o "$OUT/accountd" -lssl -lcrypto -pthread
# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES "$A/main.c" "$A/privsep.c" "$OUT/store-short.o" "$A/state.c" "$A/ops.c" "$A/worker.c" $OAUTH "$OUT/test-table.o" $FILES \
	-o "$OUT/accountd-short-frame" -lssl -lcrypto -pthread
# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES "$ROOT/tests/accountd-seed.c" $FILES -o "$OUT/accountd-seed" -lcrypto
# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES "$ROOT/tests/accountd-store-host-test.c" "$OUT/store.o" "$A/state.c" "$A/ops.c" "$A/refresh.c" "$A/keep.c" "$A/privsep.c" "$A/worker.c" \
	"$A/https.c" "$ROOT/userland/desktop/libonline/tls.c" "$ROOT/userland/desktop/libonline/http.c" "$A/provider.c" "$OUT/test-table.o" "$A/oauth.c" "$A/authorize.c" "$A/identity.c" "$A/loopback.c" "$A/signin.c" "$A/apple.c" "$ROOT/userland/desktop/mediastorage/json.c" $FILES \
	-o "$OUT/accountd-store-host-test" -lssl -lcrypto -pthread

# A short path: a socket's name has little room.
RUN=$(mktemp -d "$OUT/r.XXXXXX")
mkdir "$RUN/d" "$RUN/s" "$RUN/a" "$RUN/c" "$RUN/t" "$RUN/f"
failed=0
# A little quarantine, so that the fuzz run's memory shows growth of the daemon's own.
ASAN_OPTIONS=quarantine_size_mb=4
export ASAN_OPTIONS
scenario() {
	if ! timeout 60 "$OUT/accountd-store-host-test" "$@"; then
		echo "$1: failed"
		failed=$((failed + 1))
	fi
}
scenario direct "$RUN/d"
scenario secrets "$OUT/accountd" "$RUN/s"
scenario accounts "$OUT/accountd" "$OUT/accountd-seed" "$RUN/a"
scenario connections "$OUT/accountd" "$RUN/c"
scenario frame_timeout "$OUT/accountd-short-frame" "$RUN/t"
scenario fuzz "$OUT/accountd" "$RUN/f"

# No daemon reported a fault, and no secret of the tests reached a log.
if grep -qE 'AddressSanitizer|runtime error' "$RUN"/*/daemon.log; then
	echo "logs: a fault was reported"
	failed=$((failed + 1))
fi
if grep -qE 's3cret|app-password|refresh-token' "$RUN"/*/daemon.log; then
	echo "logs: a secret was written"
	failed=$((failed + 1))
fi

if [ "$failed" -ne 0 ]; then
	echo "accountd-store: FAIL ($failed)"
	exit 1
fi
echo "accountd-store: PASS"
