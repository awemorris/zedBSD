#!/bin/sh
# Builds accountd (linked against tests/accountd-test-table.c) and
# tests/accountd-apple-host-test.c for the host with AddressSanitizer and
# UndefinedBehaviorSanitizer, generates temporary test CA and server
# certificates with openssl under OUTDIR, runs accountd-stub-imap.py and
# accountd-stub-server.py on ephemeral 127.0.0.1 ports, and tests Apple IMAP
# login verification, Apple sign-in, Apple rejected re-verification, SET_USES
# and REMOVE.  Each scenario has a limit of 60 seconds.
#
#   sh tests/accountd-apple-host-test.sh OUTDIR
#
# Nothing is removed; each run works in a new directory under OUTDIR.  The last
# line is "accountd-apple: PASS" or "accountd-apple: FAIL (number)".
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
mkdir "$RUN/certs" "$RUN/daemon"

# Generate test CA, a valid cert for 127.0.0.1/localhost, a wrong-host cert,
# an expired cert, and a cert signed by a second (unknown) CA.
gen_certs() {
	C="$RUN/certs"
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

STUB_IMAP="$ROOT/tests/accountd-stub-imap.py"
STUB_OAUTH="$ROOT/tests/accountd-stub-server.py"
C="$RUN/certs"

# Start the IMAP stub, OAuth stub (for SET_USES / REMOVE refresh race), and three bad-cert IMAP servers.
"$PYTHON" -I "$STUB_IMAP" --cert "$C/good.pem" --key "$C/good.key" \
	--port-file "$RUN/imap.port" --mode-file "$RUN/imap-mode.json" --stats-file "$RUN/imap-stats.json" \
	--log-file "$RUN/stub-imap.log" &
PIDS="$PIDS $!"
"$PYTHON" -I "$STUB_OAUTH" --cert "$C/good.pem" --key "$C/good.key" \
	--port-file "$RUN/oauth.port" --mode-file "$RUN/oauth-mode.json" --stats-file "$RUN/oauth-stats.json" \
	--log-file "$RUN/stub-oauth.log" &
PIDS="$PIDS $!"
"$PYTHON" -I "$STUB_IMAP" --cert "$C/wrong.pem" --key "$C/wrong.key" \
	--port-file "$RUN/wrong.port" --log-file "$RUN/stub-wrong.log" &
PIDS="$PIDS $!"
"$PYTHON" -I "$STUB_IMAP" --cert "$C/expired.pem" --key "$C/expired.key" \
	--port-file "$RUN/expired.port" --log-file "$RUN/stub-expired.log" &
PIDS="$PIDS $!"
"$PYTHON" -I "$STUB_IMAP" --cert "$C/unknown.pem" --key "$C/unknown.key" \
	--port-file "$RUN/unknown.port" --log-file "$RUN/stub-unknown.log" &
PIDS="$PIDS $!"

IMAP_PORT=$(wait_port "$RUN/imap.port")
OAUTH_PORT=$(wait_port "$RUN/oauth.port")
WRONG_PORT=$(wait_port "$RUN/wrong.port")
EXPIRED_PORT=$(wait_port "$RUN/expired.port")
UNKNOWN_PORT=$(wait_port "$RUN/unknown.port")
CLOSED_PORT=$("$PYTHON" -I -c "import socket; s=socket.socket(); s.bind(('127.0.0.1', 0)); p=s.getsockname()[1]; s.close(); print(p)")

A="$ROOT/userland/desktop/accountd"
FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
INCLUDES="-I$ROOT -I$OUT/shim -idirafter $ROOT/include/libc"
COMMON="$A/https.c $ROOT/userland/desktop/libonline/tls.c $ROOT/userland/desktop/libonline/http.c $A/provider.c $A/oauth.c $A/authorize.c $A/identity.c $A/loopback.c $A/signin.c $A/apple.c $A/records.c $A/key.c $A/protocol.c $ROOT/userland/base/libpasskey/crypto-openssl.c $ROOT/userland/desktop/mediastorage/json.c"

# Compile store.c (SO_PEERCRED needs _GNU_SOURCE on host) and test-table.c pinned to the stub ports and CA.
# shellcheck disable=SC2086
"$CC" $FLAGS -D_GNU_SOURCE $INCLUDES -include "$ROOT/tests/accountd-peer-host.h" -c "$A/store.c" -o "$OUT/store.o"
# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES "-DAC_TEST_PORT=${OAUTH_PORT}U" "-DAC_TEST_IMAP_PORT=${IMAP_PORT}U" "-DAC_TEST_CA=\"$C/ca.pem\"" \
	-c "$ROOT/tests/accountd-test-table.c" -o "$RUN/test-table.o"

# Build test-table-linked accountd and the Apple host test binary.
# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES "$A/main.c" "$A/privsep.c" "$OUT/store.o" "$A/state.c" "$A/ops.c" "$A/refresh.c" "$A/keep.c" "$A/worker.c" \
	"$RUN/test-table.o" "$A/vault.c" $COMMON -o "$RUN/accountd-test" -lssl -lcrypto -pthread
# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES "$ROOT/tests/accountd-apple-host-test.c" "$OUT/store.o" "$A/state.c" "$A/ops.c" "$A/refresh.c" "$A/keep.c" \
	"$A/privsep.c" "$A/worker.c" "$RUN/test-table.o" "$A/vault.c" $COMMON -o "$RUN/accountd-apple-host-test" -lssl -lcrypto -pthread

failed=0
scenario() {
	bin=$1
	shift
	if ! timeout 60 "$bin" "$@"; then
		echo "$1: failed"
		failed=$((failed + 1))
	fi
}

scenario "$RUN/accountd-apple-host-test" unit "$IMAP_PORT" "$C/ca.pem" "$RUN/imap-mode.json" "$RUN/imap-stats.json"
scenario "$RUN/accountd-apple-host-test" imap "$IMAP_PORT" "$C/ca.pem" "$RUN/imap-mode.json" "$RUN/imap-stats.json" \
	"$WRONG_PORT" "$EXPIRED_PORT" "$UNKNOWN_PORT" "$CLOSED_PORT"
scenario "$RUN/accountd-apple-host-test" silent "$IMAP_PORT" "$C/ca.pem" "$RUN/imap-mode.json" "$RUN/imap-stats.json"
scenario "$RUN/accountd-apple-host-test" daemon "$RUN/accountd-test" "$RUN/daemon" \
	"$RUN/imap-mode.json" "$RUN/imap-stats.json" "$RUN/oauth-mode.json" "$RUN/oauth-stats.json"

# Verify no sanitizer faults and no passwords or tokens leaked to any daemon or stub log.
if grep -qE 'AddressSanitizer|runtime error' "$RUN/daemon/daemon.log"; then
	echo "logs: a sanitizer fault was reported"
	failed=$((failed + 1))
fi
if grep -qE 'pw-local-1|pw-full-2|pwstrip|applepw1|apple pw 1|bobpw-init|bobpw-new|carolpw|davepw|fillpw-|rt-ms-apple-test|stub-access-|rt-rotated-|q"b\\c"d\\' \
	"$RUN/daemon/daemon.log" "$RUN"/stub-*.log; then
	echo "logs: a password or token was written to a log"
	failed=$((failed + 1))
fi

if [ "$failed" -ne 0 ]; then
	echo "accountd-apple: FAIL ($failed)"
	exit 1
fi
echo "accountd-apple: PASS"
