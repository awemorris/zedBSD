#!/bin/sh
# Builds and runs tests/online-http-host-test.c against
# userland/desktop/libonline/tls.c and http.c with:
#   - ASan+UBSan for scenarios 1..10
#   - a plain (non-sanitizer) build for the 32 MiB streaming RSS bound (<= 24 MiB)
#   - TSan for cross-thread cancellation and concurrent SSL_CTX cache access
#
#   sh tests/online-http-host-test.sh OUTDIR
#
# Nothing is removed; each run uses a fresh directory under OUTDIR.  The last
# line is "online-http: PASS" or "online-http: FAIL (number)".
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
for header in crypto err x509; do
	printf '#include <openssl/%s.h>\n' "$header" > "$OUT/shim/crypto/$header.h"
done
printf '#include <openssl/ssl.h>\n' > "$OUT/shim/ssl/ssl.h"

RUN=$(mktemp -d "$OUT/r.XXXXXX")
mkdir "$RUN/certs" "$RUN/work"

# Generate test CA, valid SAN cert (127.0.0.1 + localhost), wrong-host cert,
# expired cert, and a cert signed by a second untrusted CA.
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
	openssl req -new -x509 -key "$C/ca.key" -subj "/CN=Online Test CA" -days 7 \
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
		-not_before 20200101000000Z -not_after 20210101000000Z -extfile "$C/good.ext" \
		-out "$C/expired.pem" 2>>"$C/openssl.log"

	openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$C/other-ca.key" 2>>"$C/openssl.log"
	openssl req -new -x509 -key "$C/other-ca.key" -subj "/CN=Other Online CA" -days 7 \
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

STUB="$ROOT/tests/online-http-stub.py"
C="$RUN/certs"

"$PYTHON" -I "$STUB" --mode main --cert "$C/good.pem" --key "$C/good.key" \
	--port-file "$RUN/main.port" --log-file "$RUN/stub-main.log" &
PIDS="$PIDS $!"
"$PYTHON" -I "$STUB" --mode main --cert "$C/wrong.pem" --key "$C/wrong.key" \
	--port-file "$RUN/wrong.port" --log-file "$RUN/stub-wrong.log" &
PIDS="$PIDS $!"
"$PYTHON" -I "$STUB" --mode main --cert "$C/expired.pem" --key "$C/expired.key" \
	--port-file "$RUN/expired.port" --log-file "$RUN/stub-expired.log" &
PIDS="$PIDS $!"
"$PYTHON" -I "$STUB" --mode main --cert "$C/unknown.pem" --key "$C/unknown.key" \
	--port-file "$RUN/unknown.port" --log-file "$RUN/stub-unknown.log" &
PIDS="$PIDS $!"
"$PYTHON" -I "$STUB" --mode tls11 --cert "$C/good.pem" --key "$C/good.key" \
	--port-file "$RUN/tls11.port" --log-file "$RUN/stub-tls11.log" &
PIDS="$PIDS $!"
"$PYTHON" -I "$STUB" --mode stall-handshake \
	--port-file "$RUN/stall.port" --log-file "$RUN/stub-stall.log" &
PIDS="$PIDS $!"

MAIN_PORT=$(wait_port "$RUN/main.port")
WRONG_PORT=$(wait_port "$RUN/wrong.port")
EXPIRED_PORT=$(wait_port "$RUN/expired.port")
UNKNOWN_PORT=$(wait_port "$RUN/unknown.port")
TLS11_PORT=$(wait_port "$RUN/tls11.port")
STALL_PORT=$(wait_port "$RUN/stall.port")
CLOSED_PORT=$("$PYTHON" -I -c "import socket; s=socket.socket(); s.bind(('127.0.0.1', 0)); p=s.getsockname()[1]; s.close(); print(p)")

BASE_FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror"
ASAN_FLAGS="$BASE_FLAGS -fsanitize=address,undefined -fno-sanitize-recover=all"
TSAN_FLAGS="$BASE_FLAGS -fsanitize=thread -fno-sanitize-recover=all"
INCLUDES="-I$ROOT -I$OUT/shim"
SRCS="$ROOT/tests/online-http-host-test.c $ROOT/userland/desktop/libonline/tls.c $ROOT/userland/desktop/libonline/http.c"

# shellcheck disable=SC2086
"$CC" $ASAN_FLAGS $INCLUDES $SRCS -o "$OUT/online-http-asan" -lssl -lcrypto -pthread
# shellcheck disable=SC2086
"$CC" $BASE_FLAGS $INCLUDES $SRCS -o "$OUT/online-http-plain" -lssl -lcrypto -pthread
# shellcheck disable=SC2086
"$CC" $TSAN_FLAGS $INCLUDES $SRCS -o "$OUT/online-http-tsan" -lssl -lcrypto -pthread

failed=0
run_case() {
	bin=$1
	name=$2
	shift 2
	if ! timeout 60 "$bin" "$name" "$@"; then
		echo "$name: failed"
		failed=$((failed + 1))
	fi
}

run_case "$OUT/online-http-asan"  roundtrip   "$C/ca.pem" "$MAIN_PORT"
run_case "$OUT/online-http-asan"  certs       "$C/ca.pem" "$C/other-ca.pem" "$RUN/work" \
	"$MAIN_PORT" "$WRONG_PORT" "$EXPIRED_PORT" "$UNKNOWN_PORT" "$TLS11_PORT"
run_case "$OUT/online-http-asan"  limits      "$C/ca.pem" "$MAIN_PORT"
run_case "$OUT/online-http-asan"  sent        "$C/ca.pem" "$MAIN_PORT" "$CLOSED_PORT"
run_case "$OUT/online-http-asan"  stream32    "$C/ca.pem" "$RUN/work" "$MAIN_PORT"
run_case "$OUT/online-http-plain" rss32       "$C/ca.pem" "$RUN/work" "$MAIN_PORT"
run_case "$OUT/online-http-asan"  range       "$C/ca.pem" "$RUN/work" "$MAIN_PORT"
run_case "$OUT/online-http-asan"  redirect    "$C/ca.pem" "$MAIN_PORT"
run_case "$OUT/online-http-asan"  pool        "$C/ca.pem" "$MAIN_PORT"
run_case "$OUT/online-http-asan"  cancel      "$C/ca.pem" "$MAIN_PORT" "$STALL_PORT"
run_case "$OUT/online-http-tsan"  cancel_tsan "$C/ca.pem" "$MAIN_PORT" "$STALL_PORT"
run_case "$OUT/online-http-asan"  errbody     "$C/ca.pem" "$RUN/work" "$MAIN_PORT"

# A redirect that the request asked to keep reaches no second server.
if ! grep -q 'GET /redir-stay$' "$RUN"/stub-main.log || grep -q 'redir-stay-land' "$RUN"/stub-main.log; then
	echo "redirect: a request that asks to stay was followed"
	failed=$((failed + 1))
fi

# Confirm no test secret appeared in any stub log.
if grep -qE 'test-tok-1|dXNlcjpwYXNz|secret-cross-host' "$RUN"/stub-*.log; then
	echo "logs: a test credential leaked into a stub log"
	failed=$((failed + 1))
fi

if [ "$failed" -ne 0 ]; then
	echo "online-http: FAIL ($failed)"
	exit 1
fi
echo "online-http: PASS"
