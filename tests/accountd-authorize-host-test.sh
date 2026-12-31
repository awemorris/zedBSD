#!/bin/sh
# Builds tests/accountd-authorize-host-test.c with accountd's sign-in page
# builder, the real provider table (no network is used) and the OAuth form
# encoder for the host with AddressSanitizer and UndefinedBehaviorSanitizer,
# and checks the page URLs, the PKCE values, the administrator's page and the
# classification of refusals.
#
#   sh tests/accountd-authorize-host-test.sh OUTDIR
#
# Nothing is removed; each run works in a new directory under OUTDIR.  The last
# line is "accountd-authorize: PASS" or "accountd-authorize: FAIL (number)".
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
"$CC" $FLAGS $INCLUDES "$ROOT/tests/accountd-authorize-host-test.c" "$A/authorize.c" "$A/provider.c" "$A/provider-table.c" \
	"$A/oauth.c" "$A/https.c" "$ROOT/userland/desktop/libonline/tls.c" "$ROOT/userland/desktop/libonline/http.c" "$A/protocol.c" "$ROOT/userland/base/libpasskey/crypto-openssl.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" -o "$RUN/accountd-authorize-host-test" -lssl -lcrypto -pthread

if ! timeout 60 "$RUN/accountd-authorize-host-test"; then
	echo "accountd-authorize: FAIL (1)"
	exit 1
fi
echo "accountd-authorize: PASS"
