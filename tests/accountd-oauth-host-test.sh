#!/bin/sh
# Builds accountd (linked against tests/accountd-test-table.c) and
# tests/accountd-oauth-host-test.c for the host with AddressSanitizer and
# UndefinedBehaviorSanitizer, generates temporary test CA and server
# certificates with openssl under OUTDIR, runs accountd-stub-server.py on
# ephemeral 127.0.0.1 ports, and tests HTTPS, OAuth refresh classification,
# save-before-answer ordering, version-mismatch discard, coalescing and
# end-to-end daemon refresh.  Each scenario has a limit of 60 seconds.
#
#   sh tests/accountd-oauth-host-test.sh OUTDIR
#
# Nothing is removed; each run works in a new directory under OUTDIR.  The last
# line is "accountd-oauth: PASS" or "accountd-oauth: FAIL (number)".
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
mkdir "$RUN/certs" "$RUN/unit" "$RUN/daemon"

# Generate test CA, a valid cert for 127.0.0.1/localhost, a wrong-host cert,
# an expired cert, and a cert signed by a second (unknown) CA.
gen_certs() {
	C="$RUN/certs"
	cat > "$C/ca.ext" <<'EOF'
basicConstraints=critical,CA:TRUE
keyUsage=critical,keyCertSign,cRLSign
EOF
	cat > "$C/good.ext" <<'EOF'
basicConstraints=CA:FALSE
keyUsage=critical,digitalSignature,keyEncipherment
extendedKeyUsage=serverAuth
subjectAltName=IP:127.0.0.1,DNS:localhost
EOF
	cat > "$C/wrong.ext" <<'EOF'
basicConstraints=CA:FALSE
keyUsage=critical,digitalSignature,keyEncipherment
extendedKeyUsage=serverAuth
subjectAltName=DNS:wrong.example,IP:127.0.0.2
EOF

	openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$C/ca.key" 2>>"$C/openssl.log"
	openssl req -new -x509 -key "$C/ca.key" -subj "/CN=Test CA" -days 7 \
		-addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign" \
		-out "$C/ca.pem" 2>>"$C/openssl.log"

	openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$C/good.key" 2>>"$C/openssl.log"
	openssl req -new -key "$C/good.key" -subj "/CN=localhost" -out "$C/good.csr" 2>>"$C/openssl.log"
	openssl x509 -req -in "$C/good.csr" -CA "$C/ca.pem" -CAkey "$C/ca.key" -CAcreateserial \
		-days 7 -extfile "$C/good.ext" -out "$C/good.pem" 2>>"$C/openssl.log"

	openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$C/wrong.key" 2>>"$C/openssl.log"
	openssl req -new -key "$C/wrong.key" -subj "/CN=wrong.example" -out "$C/wrong.csr" 2>>"$C/openssl.log"
	openssl x509 -req -in "$C/wrong.csr" -CA "$C/ca.pem" -CAkey "$C/ca.key" -CAcreateserial \
		-days 7 -extfile "$C/wrong.ext" -out "$C/wrong.pem" 2>>"$C/openssl.log"

	openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$C/expired.key" 2>>"$C/openssl.log"
	openssl req -new -key "$C/expired.key" -subj "/CN=localhost" -out "$C/expired.csr" 2>>"$C/openssl.log"
	openssl x509 -req -in "$C/expired.csr" -CA "$C/ca.pem" -CAkey "$C/ca.key" -CAcreateserial \
		-not_before 20200101000000Z -not_after 20210101000000Z -extfile "$C/good.ext" -out "$C/expired.pem" 2>>"$C/openssl.log"

	openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$C/other-ca.key" 2>>"$C/openssl.log"
	openssl req -new -x509 -key "$C/other-ca.key" -subj "/CN=Other CA" -days 7 \
		-addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign" \
		-out "$C/other-ca.pem" 2>>"$C/openssl.log"
	openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$C/unknown.key" 2>>"$C/openssl.log"
	openssl req -new -key "$C/unknown.key" -subj "/CN=localhost" -out "$C/unknown.csr" 2>>"$C/openssl.log"
	openssl x509 -req -in "$C/unknown.csr" -CA "$C/other-ca.pem" -CAkey "$C/other-ca.key" -CAcreateserial \
		-days 7 -extfile "$C/good.ext" -out "$C/unknown.pem" 2>>"$C/openssl.log"
}

gen_certs

# Track background stub servers and terminate them on exit.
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

STUB="$ROOT/tests/accountd-stub-server.py"
C="$RUN/certs"

# Start the main OAuth stub server, the raw framing server, and three bad-cert servers.
"$PYTHON" -I "$STUB" --cert "$C/good.pem" --key "$C/good.key" \
	--port-file "$RUN/oauth.port" --mode-file "$RUN/mode.json" --stats-file "$RUN/stats.json" \
	--log-file "$RUN/stub-oauth.log" &
PIDS="$PIDS $!"
"$PYTHON" -I "$STUB" --raw --cert "$C/good.pem" --key "$C/good.key" \
	--port-file "$RUN/raw.port" --log-file "$RUN/stub-raw.log" &
PIDS="$PIDS $!"
"$PYTHON" -I "$STUB" --raw --cert "$C/wrong.pem" --key "$C/wrong.key" \
	--port-file "$RUN/wrong.port" --log-file "$RUN/stub-wrong.log" &
PIDS="$PIDS $!"
"$PYTHON" -I "$STUB" --raw --cert "$C/expired.pem" --key "$C/expired.key" \
	--port-file "$RUN/expired.port" --log-file "$RUN/stub-expired.log" &
PIDS="$PIDS $!"
"$PYTHON" -I "$STUB" --raw --cert "$C/unknown.pem" --key "$C/unknown.key" \
	--port-file "$RUN/unknown.port" --log-file "$RUN/stub-unknown.log" &
PIDS="$PIDS $!"

OAUTH_PORT=$(wait_port "$RUN/oauth.port")
RAW_PORT=$(wait_port "$RUN/raw.port")
WRONG_PORT=$(wait_port "$RUN/wrong.port")
EXPIRED_PORT=$(wait_port "$RUN/expired.port")
UNKNOWN_PORT=$(wait_port "$RUN/unknown.port")
# Pick an unbound loopback port for the connection-refused test.
CLOSED_PORT=$("$PYTHON" -I -c "import socket; s=socket.socket(); s.bind(('127.0.0.1', 0)); p=s.getsockname()[1]; s.close(); print(p)")

A="$ROOT/userland/desktop/accountd"
FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
INCLUDES="-I$ROOT -I$OUT/shim -idirafter $ROOT/include/libc"
COMMON="$A/https.c $ROOT/userland/desktop/libonline/tls.c $ROOT/userland/desktop/libonline/http.c $A/provider.c $A/oauth.c $A/authorize.c $A/identity.c $A/loopback.c $A/signin.c $A/apple.c $A/records.c $A/key.c $A/protocol.c $ROOT/userland/base/libpasskey/crypto-openssl.c $ROOT/userland/desktop/mediastorage/json.c"

# Compile store.c (SO_PEERCRED needs _GNU_SOURCE on host) and test-table.c pinned to the stub port and CA.
# shellcheck disable=SC2086
"$CC" $FLAGS -D_GNU_SOURCE $INCLUDES -include "$ROOT/tests/accountd-peer-host.h" -c "$A/store.c" -o "$OUT/store.o"
# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES "-DAC_TEST_PORT=${OAUTH_PORT}U" "-DAC_TEST_CA=\"$C/ca.pem\"" \
	-c "$ROOT/tests/accountd-test-table.c" -o "$RUN/test-table.o"

# Build test-table-linked accountd, the main OAuth host test binary, and the save-order binary.
# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES "$A/main.c" "$A/privsep.c" "$OUT/store.o" "$A/state.c" "$A/ops.c" "$A/refresh.c" "$A/keep.c" "$A/worker.c" \
	"$RUN/test-table.o" "$A/vault.c" $COMMON -o "$RUN/accountd-test" -lssl -lcrypto -pthread
# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES "$ROOT/tests/accountd-oauth-host-test.c" "$OUT/store.o" "$A/state.c" "$A/ops.c" "$A/refresh.c" "$A/keep.c" \
	"$A/privsep.c" "$A/worker.c" "$RUN/test-table.o" "$A/vault.c" $COMMON -o "$RUN/accountd-oauth-host-test" -lssl -lcrypto -pthread
# shellcheck disable=SC2086
"$CC" $FLAGS -DAC_ORDER_WRAP $INCLUDES "$ROOT/tests/accountd-oauth-host-test.c" "$OUT/store.o" "$A/state.c" "$A/ops.c" \
	"$A/refresh.c" "$A/keep.c" "$A/privsep.c" "$A/worker.c" "$RUN/test-table.o" $COMMON -o "$RUN/accountd-order-host-test" -lssl -lcrypto -pthread

failed=0
scenario() {
	bin=$1
	shift
	if ! timeout 60 "$bin" "$@"; then
		echo "$1: failed"
		failed=$((failed + 1))
	fi
}

scenario "$RUN/accountd-oauth-host-test" unit "$RUN/unit"
scenario "$RUN/accountd-oauth-host-test" https "$C/ca.pem" "$RAW_PORT" "$WRONG_PORT" "$EXPIRED_PORT" "$UNKNOWN_PORT" "$CLOSED_PORT"
scenario "$RUN/accountd-order-host-test" order
scenario "$RUN/accountd-oauth-host-test" daemon "$RUN/accountd-test" "$RUN/daemon" "$RUN/mode.json" "$RUN/stats.json"

# Verify no sanitizer faults and no token, refresh token, secret or error_description text leaked to any log.
if grep -qE 'AddressSanitizer|runtime error' "$RUN"/daemon/*/daemon.log; then
	echo "logs: a sanitizer fault was reported"
	failed=$((failed + 1))
fi
if grep -qE 'stub-access-|rt-rotated-|rt-msw-init|rt-msp-init|rt-google-init|rt-sf-0|rt-kill-0|rt-err-|g-test-secret-val|SENSITIVE_DESC_DO_NOT_LOG' \
	"$RUN"/daemon/*/daemon.log "$RUN"/stub-*.log; then
	echo "logs: a secret or raw error_description was written to a log"
	failed=$((failed + 1))
fi

if [ "$failed" -ne 0 ]; then
	echo "accountd-oauth: FAIL ($failed)"
	exit 1
fi
echo "accountd-oauth: PASS"
