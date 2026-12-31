#!/bin/sh
# Builds tests/accountd-vault-host-test.c with the account daemon's storage
# (records, vault, key) and libpasskey's cryptography on the host's libcrypto
# under AddressSanitizer and UndefinedBehaviorSanitizer, and runs each
# scenario with a limit of 60 seconds.
#
#   sh tests/accountd-vault-host-test.sh OUTDIR
#
# Nothing is removed; each run works in new directories under OUTDIR.  The last
# line is "accountd-vault: PASS" or "accountd-vault: FAIL (number)", the number
# of scenarios that failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
if [ $# -ne 1 ]; then
	echo "usage: $0 OUTDIR" >&2
	exit 2
fi
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$1"
OUT=$(cd "$1" && pwd)
CC=${CC:-cc}

# crypto-openssl.c includes <crypto/*.h> (libcrypto's headers); on the host they are OpenSSL's own.
mkdir -p "$OUT/shim/crypto"
for header in core_names crypto evp hmac kdf params rand; do
	printf '#include <openssl/%s.h>\n' "$header" > "$OUT/shim/crypto/$header.h"
done

"$CC" -std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$ROOT" -I"$OUT/shim" "$ROOT/tests/accountd-vault-host-test.c" \
	"$ROOT/userland/desktop/accountd/records.c" "$ROOT/userland/desktop/accountd/vault.c" \
	"$ROOT/userland/desktop/accountd/key.c" "$ROOT/userland/desktop/accountd/protocol.c" \
	"$ROOT/userland/base/libpasskey/crypto-openssl.c" -o "$OUT/accountd-vault-host-test" -lcrypto

failed=0
for scenario in key round calls refuse flip other limit unknown foreign disk size unreadable stale; do
	if ! timeout 600 "$OUT/accountd-vault-host-test" "$OUT" "$scenario"; then
		echo "$scenario: failed"
		failed=$((failed + 1))
	fi
done

if [ "$failed" -ne 0 ]; then
	echo "accountd-vault: FAIL ($failed)"
	exit 1
fi
echo "accountd-vault: PASS"
