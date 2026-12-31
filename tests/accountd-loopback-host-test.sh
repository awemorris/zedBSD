#!/bin/sh
# Builds tests/accountd-loopback-host-test.c with accountd's loopback listener
# for the host with AddressSanitizer and UndefinedBehaviorSanitizer and runs
# it: the listener is opened on a free port of this machine, a forked client
# sends it requests, and the outcome of the wait is checked.  No certificate
# or server is needed.
#
#   sh tests/accountd-loopback-host-test.sh OUTDIR
#
# Nothing is removed; each run works in a new directory under OUTDIR.  The last
# line is "accountd-loopback: PASS" or "accountd-loopback: FAIL (number)".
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

# Build-time header shims mapping <crypto/*.h> and <ssl/*.h> to host OpenSSL.
mkdir -p "$OUT/shim/crypto" "$OUT/shim/ssl"
for header in core_names crypto err evp hmac kdf params rand x509; do
	printf '#include <openssl/%s.h>\n' "$header" > "$OUT/shim/crypto/$header.h"
done
printf '#include <openssl/ssl.h>\n' > "$OUT/shim/ssl/ssl.h"

RUN=$(mktemp -d "$OUT/r.XXXXXX")

A="$ROOT/userland/desktop/accountd"
FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
INCLUDES="-I$ROOT -I$OUT/shim -idirafter $ROOT/include/libc"

# shellcheck disable=SC2086
"$CC" $FLAGS $INCLUDES "$ROOT/tests/accountd-loopback-host-test.c" "$A/loopback.c" "$A/https.c" "$ROOT/userland/desktop/libonline/tls.c" "$ROOT/userland/desktop/libonline/http.c" "$A/protocol.c" \
	"$ROOT/userland/base/libpasskey/crypto-openssl.c" -o "$RUN/accountd-loopback-host-test" -lssl -lcrypto -pthread

if ! timeout 120 "$RUN/accountd-loopback-host-test"; then
	echo "accountd-loopback: FAIL (1)"
	exit 1
fi
echo "accountd-loopback: PASS"
