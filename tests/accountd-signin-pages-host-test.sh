#!/bin/sh
# Checks that a sign-in's pages, shown by the browser program itself, come back
# to the program that asked: accountd's network worker opens its port, the
# browser shows the pages of tests/accountd-stub-server.py (https, with the
# headers and cookies large services send), the last of them leads to
# http://localhost or http://127.0.0.1, and the worker exchanges the code.  The
# pages go on by a redirect, by a script, by a refresh, by forms, through
# another site and back, and after Back.  The browser is the host build's, run
# without a window, in the program's calls (--async) and on its own threads.
#
#   BROWSER=path/to/browser sh tests/accountd-signin-pages-host-test.sh OUTDIR
#
# Nothing is removed; each run works in a new directory under OUTDIR.  The last
# line is "accountd-signin-pages: PASS" or "accountd-signin-pages: FAIL (number)".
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
export BROWSER=${BROWSER:-$ROOT/build/browser-linux/bin/browser}
if [ ! -x "$BROWSER" ]; then
	echo "accountd-signin-pages: FAIL (no browser at $BROWSER)"
	exit 1
fi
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

A="$ROOT/userland/desktop/accountd"
FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
INCLUDES="-I$ROOT -I$OUT/shim -idirafter $ROOT/include/libc"
WORKER="$A/signin.c $A/records.c $A/vault.c $A/key.c $A/worker.c $A/loopback.c $A/authorize.c $A/identity.c $A/apple.c $A/oauth.c $A/https.c $ROOT/userland/desktop/libonline/tls.c $ROOT/userland/desktop/libonline/http.c $A/provider.c $A/protocol.c $ROOT/userland/base/libpasskey/crypto-openssl.c $ROOT/userland/desktop/mediastorage/json.c"
# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES "-DAC_TEST_PORT=${PORT}U" "-DAC_TEST_CA=\"$C/ca.pem\"" \
	"$ROOT/tests/accountd-signin-host-test.c" "$ROOT/tests/accountd-test-table.c" $WORKER \
	-o "$RUN/accountd-signin-host-test" -lssl -lcrypto -pthread

# Runs the browser program in the place of tests/accountd-browser.py: succeeds when it ends well and wrote PAGES_EXPECT.
cat > "$RUN/browser.py" <<'PY'
import argparse, os, subprocess, sys
parser = argparse.ArgumentParser()
for name in ("--ca", "--url-file", "--page"):
    parser.add_argument(name)
arguments = parser.parse_args()
with open(arguments.url_file, encoding="ascii") as handle:
    url = handle.read().strip()
keys = os.environ["PAGES_KEYS"]
command = [os.environ["BROWSER"]] + (["--run", "--key=" + keys] if keys else ["--dump=dom"])
command += [os.environ["PAGES_MODE"], "--follow=9", "--settle-ms=1500", "--width=640", "--height=480"]
command += ["--ca-file=" + arguments.ca, url]
done = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60, check=False)
with open(arguments.page, "wb") as handle:
    handle.write(done.stdout)
if done.returncode != 0 or os.environ["PAGES_EXPECT"].encode("ascii") not in done.stdout.replace(b"\n", b" "):
    print("browser: ended with %d, without what was expected" % done.returncode)
    sys.exit(1)
PY

# Signs in to a service with the pages of a shape, in both of the browser's modes.
failed=0
check() {
	for PAGES_MODE in --async --threads; do
		PAGES_KEYS=$4 PAGES_EXPECT=$5
		export PAGES_MODE PAGES_KEYS PAGES_EXPECT
		printf '%s' "$3" > "$RUN/mode.json"
		mkdir -p "$RUN/work/$1$PAGES_MODE"
		if timeout 120 "$RUN/accountd-signin-host-test" "$2" "$RUN/mode.json" "$RUN/stats.json" "$C/ca.pem" \
			"$RUN/providers.conf" "$RUN/no-providers.conf" "$RUN/browser.py" "$RUN/work/$1$PAGES_MODE" \
			> "$RUN/work/$1$PAGES_MODE/log" 2>&1; then
			echo "PASS $1 $PAGES_MODE"
		else
			echo "FAIL $1 $PAGES_MODE"
			cat "$RUN/work/$1$PAGES_MODE/log"
			failed=$((failed + 1))
		fi
	done
}
check redirect work '{"mode":"ok"}' "" Done.
check redirect_number google '{"mode":"ok"}' "" Done.
for shape in script replace refresh form fetch sites; do
	check "$shape" work "{\"mode\":\"ok\",\"page\":\"$shape\"}" "" Done.
done
check script_number google '{"mode":"ok","page":"script"}' "" Done.
check sites_personal personal '{"mode":"ok","page":"sites"}' "" Done.
check twice work '{"mode":"ok","page":"twice"}' "" ""

# Back from the second page starts the first again, and the sign-in still ends; the program's page cannot be loaded again.
check back work '{"mode":"ok","page":"keys"}' n,z,b,z,n,z,n,z \
	"page /ms-work/authorize page /step/consent page /ms-work/authorize page /step/consent"
check reload work '{"mode":"ok","page":"keys"}' n,z,n,z,ctrl+r,z "page /ms-work/authorize page /step/consent"

if [ "$failed" -ne 0 ]; then
	echo "accountd-signin-pages: FAIL ($failed)"
	exit 1
fi
echo "accountd-signin-pages: PASS"
