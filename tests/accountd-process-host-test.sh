#!/bin/sh
# Builds accountd for the host and tests/accountd-process-host-test.c with
# AddressSanitizer and UndefinedBehaviorSanitizer, and runs the daemon's
# processes as an ordinary user: the rule of the users' numbers, one job
# through the parent of the workers, the limits of the workers, and the
# daemon's start, answers and end.  Each scenario has a limit of 60 seconds.
#
#   sh tests/accountd-process-host-test.sh OUTDIR
#
# Nothing is removed; each run works in a new directory under OUTDIR.  The last
# line is "accountd-process: PASS" or "accountd-process: FAIL (number)".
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

A="$ROOT/userland/desktop/accountd"
FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
# -idirafter: the tree's headers only for <keiland/...>, the host's own for the rest.
INCLUDES="-I$ROOT -I$OUT/shim -idirafter $ROOT/include/libc"
OAUTH="$A/refresh.c $A/keep.c $A/https.c $ROOT/userland/desktop/libonline/tls.c $ROOT/userland/desktop/libonline/http.c $A/provider.c $A/provider-table.c $A/oauth.c $A/authorize.c $A/identity.c $A/loopback.c $A/apple.c $ROOT/userland/desktop/mediastorage/json.c"

# The peer of a socket is asked with SO_PEERCRED on the host, which needs _GNU_SOURCE.
# shellcheck disable=SC2086
"$CC" $FLAGS -D_GNU_SOURCE $INCLUDES -include "$ROOT/tests/accountd-peer-host.h" -c "$A/store.c" -o "$OUT/store.o"
# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES "$A/main.c" "$A/privsep.c" "$OUT/store.o" "$A/state.c" "$A/ops.c" "$A/worker.c" "$A/signin.c" $OAUTH \
	"$A/records.c" "$A/vault.c" "$A/key.c" "$A/protocol.c" "$ROOT/userland/base/libpasskey/crypto-openssl.c" \
	-o "$OUT/accountd" -lssl -lcrypto -pthread
cat > "$OUT/sleeping-worker.c" <<'EOF'
#include "userland/desktop/accountd/worker.h"
#include <unistd.h>
int
ac_worker_run(
	int job)
{
	(void)job;
	for (;;)
		(void)pause();
}
EOF
# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES "$A/main.c" "$A/privsep.c" "$OUT/store.o" "$A/state.c" "$A/ops.c" "$OUT/sleeping-worker.c" $OAUTH \
	"$A/records.c" "$A/vault.c" "$A/key.c" "$A/protocol.c" "$ROOT/userland/base/libpasskey/crypto-openssl.c" \
	-o "$OUT/accountd-sleeping" -lssl -lcrypto -pthread
# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES "$ROOT/tests/accountd-process-host-test.c" "$A/privsep.c" "$A/worker.c" "$A/signin.c" \
	"$A/https.c" "$ROOT/userland/desktop/libonline/tls.c" "$ROOT/userland/desktop/libonline/http.c" "$A/provider.c" "$A/provider-table.c" "$A/oauth.c" "$A/authorize.c" "$A/identity.c" "$A/loopback.c" "$A/apple.c" "$A/protocol.c" \
	"$ROOT/userland/base/libpasskey/crypto-openssl.c" "$ROOT/userland/desktop/mediastorage/json.c" \
	-o "$OUT/accountd-process-host-test" -lssl -lcrypto -pthread
# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES -DSLEEPING_WORKER "$ROOT/tests/accountd-process-host-test.c" "$A/privsep.c" "$A/protocol.c" \
	-o "$OUT/accountd-process-limits-test"

# A short path: a socket's name has little room.
RUN=$(mktemp -d "$OUT/r.XXXXXX")
failed=0
for scenario in ids job; do
	if ! timeout 60 "$OUT/accountd-process-host-test" "$scenario"; then
		echo "$scenario: failed"
		failed=$((failed + 1))
	fi
done
if ! timeout 60 "$OUT/accountd-process-limits-test" limits; then
	echo "limits: failed"
	failed=$((failed + 1))
fi
if ! timeout 60 "$OUT/accountd-process-host-test" daemon "$OUT/accountd" "$RUN"; then
	echo "daemon: failed"
	failed=$((failed + 1))
fi
if ! timeout 60 "$OUT/accountd-process-host-test" sigkill "$OUT/accountd" "$OUT/accountd-sleeping" "$RUN/k"; then
	echo "sigkill: failed"
	failed=$((failed + 1))
fi

if [ "$failed" -ne 0 ]; then
	echo "accountd-process: FAIL ($failed)"
	exit 1
fi
echo "accountd-process: PASS"
