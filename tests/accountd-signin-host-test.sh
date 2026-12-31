#!/bin/sh
# Builds tests/accountd-signin-host-test.c with accountd's network worker and
# the test provider table for the host with AddressSanitizer and
# UndefinedBehaviorSanitizer, generates a temporary test CA and server
# certificate with openssl under OUTDIR, runs accountd-stub-server.py on an
# ephemeral 127.0.0.1 port and runs the sign-in job with
# tests/accountd-browser.py as the browser.  A second program, built with a
# short wait, checks the sign-in nobody finishes, and a third run asks an
# accountd built with the test table to add and re-sign-in accounts.  The logs are searched for
# tokens and addresses afterwards.
#
#   sh tests/accountd-signin-host-test.sh OUTDIR
#
# Nothing is removed; each run works in a new directory under OUTDIR.  The last
# line is "accountd-signin: PASS" or "accountd-signin: FAIL (number)".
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
mkdir "$RUN/certs" "$RUN/work"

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

# The client settings: with identifiers, and with none.
cat > "$RUN/providers.conf" <<'END'
microsoft.client_id=test-ms-client
google.client_id=test-google-client
google.client_secret=g-test-secret-val
END
: > "$RUN/no-providers.conf"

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
# A port nobody listens on, for the Apple server a password sign-in would reach.
CLOSED_PORT=$("$PYTHON" -I -c "import socket; s=socket.socket(); s.bind(('127.0.0.1', 0)); p=s.getsockname()[1]; s.close(); print(p)")

A="$ROOT/userland/desktop/accountd"
FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
INCLUDES="-I$ROOT -I$OUT/shim -idirafter $ROOT/include/libc"
WORKER="$A/worker.c $A/loopback.c $A/authorize.c $A/identity.c $A/apple.c $A/oauth.c $A/https.c $ROOT/userland/desktop/libonline/tls.c $ROOT/userland/desktop/libonline/http.c $A/provider.c $A/protocol.c $ROOT/userland/base/libpasskey/crypto-openssl.c $ROOT/userland/desktop/mediastorage/json.c"

# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES "-DAC_TEST_PORT=${PORT}U" "-DAC_TEST_IMAP_PORT=${CLOSED_PORT}U" "-DAC_TEST_CA=\"$C/ca.pem\"" \
	-c "$ROOT/tests/accountd-test-table.c" -o "$RUN/test-table.o"
# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES "$ROOT/tests/accountd-signin-host-test.c" "$A/signin.c" "$A/records.c" "$A/vault.c" "$A/key.c" \
	$WORKER "$RUN/test-table.o" -o "$RUN/accountd-signin-host-test" -lssl -lcrypto -pthread
# shellcheck disable=SC2086
"$CC" $FLAGS -DAC_SIGN_IN_WAIT_MS=1500 $INCLUDES "$ROOT/tests/accountd-signin-host-test.c" "$A/signin.c" \
	"$A/records.c" "$A/vault.c" "$A/key.c" $WORKER "$RUN/test-table.o" -o "$RUN/accountd-signin-short-host-test" -lssl -lcrypto -pthread

# The daemon with the test table, and the tool that fills a user's file.
DAEMON="$A/main.c $A/privsep.c $A/state.c $A/ops.c $A/refresh.c $A/keep.c $A/records.c $A/vault.c $A/key.c $A/signin.c"
# shellcheck disable=SC2086
"$CC" $FLAGS -D_GNU_SOURCE $INCLUDES -include "$ROOT/tests/accountd-peer-host.h" -c "$A/store.c" -o "$RUN/store.o"
# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES $DAEMON $WORKER "$RUN/store.o" "$RUN/test-table.o" -o "$RUN/accountd-test" -lssl -lcrypto -pthread
# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES "$ROOT/tests/accountd-seed.c" "$A/records.c" "$A/vault.c" "$A/key.c" "$A/protocol.c" \
	"$ROOT/userland/base/libpasskey/crypto-openssl.c" -o "$RUN/accountd-seed" -lcrypto

failed=0
scenario() {
	name=$1
	shift
	if ! timeout 120 "$@" >> "$RUN/test.log" 2>&1; then
		echo "$name: failed"
		failed=$((failed + 1))
	fi
}

scenario job "$RUN/accountd-signin-host-test" job "$RUN/mode.json" "$RUN/stats.json" "$C/ca.pem" \
	"$RUN/providers.conf" "$RUN/no-providers.conf" "$ROOT/tests/accountd-browser.py" "$RUN/work"
scenario expiry "$RUN/accountd-signin-short-host-test" expiry "$RUN/mode.json" "$RUN/stats.json" "$C/ca.pem" \
	"$RUN/providers.conf" "$RUN/no-providers.conf" "$ROOT/tests/accountd-browser.py" "$RUN/work"
scenario daemon "$RUN/accountd-signin-host-test" daemon "$RUN/mode.json" "$RUN/stats.json" "$C/ca.pem" \
	"$RUN/providers.conf" "$RUN/no-providers.conf" "$ROOT/tests/accountd-browser.py" "$RUN/work" \
	"$RUN/accountd-test" "$RUN/accountd-seed"
cat "$RUN/test.log"

# No sanitizer fault, and no token, code, address or error description may be written.
if grep -qE 'AddressSanitizer|runtime error' "$RUN/test.log" "$RUN"/work/*/daemon.log; then
	echo "logs: a sanitizer fault was reported"
	failed=$((failed + 1))
fi
if grep -qE 'stub-access-|stub-code-|rt-signin-|rt-rotated-|g-test-secret-val|SENSITIVE_DESC_DO_NOT_LOG|contoso|outlook\.example|hanako' \
	"$RUN/test.log" "$RUN/stub-oauth.log" "$RUN"/work/*/daemon.log; then
	echo "logs: a secret, an address or a raw error_description was written to a log"
	failed=$((failed + 1))
fi

if [ "$failed" -ne 0 ]; then
	echo "accountd-signin: FAIL ($failed)"
	exit 1
fi
echo "accountd-signin: PASS"
