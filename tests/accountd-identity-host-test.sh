#!/bin/sh
# Builds tests/accountd-identity-host-test.c with accountd's sign-in page
# builder, code exchange and identity reader and the test provider table for
# the host with AddressSanitizer and UndefinedBehaviorSanitizer, generates a
# temporary test CA and server certificate with openssl under OUTDIR, runs
# accountd-stub-server.py on an ephemeral 127.0.0.1 port, and tests the code
# exchange, the reading of the id_token and Microsoft Graph's /me.  The logs
# are searched for tokens and addresses afterwards.
#
#   sh tests/accountd-identity-host-test.sh OUTDIR
#
# Nothing is removed; each run works in a new directory under OUTDIR.  The last
# line is "accountd-identity: PASS" or "accountd-identity: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
if [ $# -ne 1 ]; then
	echo "usage: $0 OUTDIR" >&2
	exit 2
fi
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$1"
OUT=$(cd "$1" && pwd -P)
CC=${CC:-cc}
PYTHON=/usr/bin/python3

# Build-time header shims mapping <crypto/*.h> and <ssl/*.h> to host OpenSSL.
mkdir -p "$OUT/shim/crypto" "$OUT/shim/ssl"
for header in core_names crypto err evp hmac kdf params rand x509; do
	printf '#include <openssl/%s.h>\n' "$header" > "$OUT/shim/crypto/$header.h"
done
printf '#include <openssl/ssl.h>\n' > "$OUT/shim/ssl/ssl.h"

RUN=$(mktemp -d "$OUT/r.XXXXXX")
mkdir "$RUN/certs"

# Generate the test CA and a certificate for 127.0.0.1/localhost.
C="$RUN/certs"
cat > "$C/good.ext" <<'END'
basicConstraints=CA:FALSE
keyUsage=critical,digitalSignature,keyEncipherment
extendedKeyUsage=serverAuth
subjectAltName=IP:127.0.0.1,DNS:localhost
END
openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$C/ca.key" 2>>"$C/openssl.log"
openssl req -new -x509 -key "$C/ca.key" -subj "/CN=Test CA" -days 7 \
	-addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign" \
	-out "$C/ca.pem" 2>>"$C/openssl.log"
openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$C/good.key" 2>>"$C/openssl.log"
openssl req -new -key "$C/good.key" -subj "/CN=localhost" -out "$C/good.csr" 2>>"$C/openssl.log"
openssl x509 -req -in "$C/good.csr" -CA "$C/ca.pem" -CAkey "$C/ca.key" -CAcreateserial \
	-days 7 -extfile "$C/good.ext" -out "$C/good.pem" 2>>"$C/openssl.log"

# Track the stub server and stop it on exit.
PIDS=""
cleanup() {
	for pid in $PIDS; do
		kill "$pid" 2>/dev/null || true
	done
	for pid in $PIDS; do
		wait "$pid" 2>/dev/null || true
	done
}
trap cleanup EXIT

wait_port() {
	i=0
	while [ ! -s "$1" ]; do
		i=$((i + 1))
		if [ "$i" -ge 100 ]; then
			echo "stub server failed to write $1" >&2
			exit 1
		fi
		sleep 0.05
	done
	tr -d '\r\n' < "$1"
}

"$PYTHON" -I "$ROOT/tests/accountd-stub-server.py" --cert "$C/good.pem" --key "$C/good.key" \
	--port-file "$RUN/oauth.port" --mode-file "$RUN/mode.json" --stats-file "$RUN/stats.json" \
	--log-file "$RUN/stub-oauth.log" &
PIDS="$PIDS $!"
PORT=$(wait_port "$RUN/oauth.port")

A="$ROOT/userland/desktop/accountd"
FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
INCLUDES="-I$ROOT -I$OUT/shim -idirafter $ROOT/include/libc"

# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES "-DAC_TEST_PORT=${PORT}U" "-DAC_TEST_CA=\"$C/ca.pem\"" \
	-c "$ROOT/tests/accountd-test-table.c" -o "$RUN/test-table.o"
# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES "$ROOT/tests/accountd-identity-host-test.c" "$A/authorize.c" "$A/identity.c" "$A/provider.c" \
	"$A/oauth.c" "$A/https.c" "$ROOT/userland/desktop/libonline/tls.c" "$ROOT/userland/desktop/libonline/http.c" "$A/protocol.c" "$RUN/test-table.o" "$ROOT/userland/base/libpasskey/crypto-openssl.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" -o "$RUN/accountd-identity-host-test" -lssl -lcrypto -pthread

failed=0
if ! timeout 120 "$RUN/accountd-identity-host-test" "$RUN/mode.json" "$RUN/stats.json" > "$RUN/test.log" 2>&1; then
	echo "identity: failed"
	failed=$((failed + 1))
fi
cat "$RUN/test.log"

# No sanitizer fault, and no token, code, address or error description may be written.
if grep -qE 'AddressSanitizer|runtime error' "$RUN/test.log"; then
	echo "logs: a sanitizer fault was reported"
	failed=$((failed + 1))
fi
if grep -qE 'stub-access-|stub-code-|rt-signin-|SENSITIVE_DESC_DO_NOT_LOG|adele' "$RUN/test.log" "$RUN/stub-oauth.log"; then
	echo "logs: a secret, an address or a raw error_description was written to a log"
	failed=$((failed + 1))
fi

if [ "$failed" -ne 0 ]; then
	echo "accountd-identity: FAIL ($failed)"
	exit 1
fi
echo "accountd-identity: PASS"
