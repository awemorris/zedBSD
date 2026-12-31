#!/bin/sh
# Builds and runs malformed-reply parser tests for accountd's HTTPS, OAuth JSON
# and Apple IMAP code under AddressSanitizer, LeakSanitizer and
# UndefinedBehaviorSanitizer without touching the network or any keys.
#
#   sh tests/accountd-reply-host-test.sh OUTDIR
#
# Set AC_REPLY_ROUNDS to change the total round count across the three parsers
# (default: 240000).  Nothing is removed.  The last line is
# "accountd-reply: PASS" or "accountd-reply: FAIL (number)".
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

TOTAL=${AC_REPLY_ROUNDS:-240000}
PER=$(( (TOTAL + 2) / 3 ))
if [ "$PER" -lt 1 ]; then
	PER=1
fi

# Header shims mapping <crypto/*.h> and <ssl/*.h> to host OpenSSL for the HTTPS client.
mkdir -p "$OUT/shim/crypto" "$OUT/shim/ssl"
for header in core_names crypto err evp hmac kdf params rand x509; do
	printf '#include <openssl/%s.h>\n' "$header" > "$OUT/shim/crypto/$header.h"
done
printf '#include <openssl/ssl.h>\n' > "$OUT/shim/ssl/ssl.h"

FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
INCLUDES="-I$ROOT -I$OUT/shim -idirafter $ROOT/include/libc"

# shellcheck disable=SC2086
"$CC" $FLAGS -DTARGET_HTTPS $INCLUDES "$ROOT/tests/accountd-reply-host-test.c" \
	-o "$OUT/reply-https" -lssl -lcrypto -pthread
# shellcheck disable=SC2086
"$CC" $FLAGS -DTARGET_OAUTH $INCLUDES "$ROOT/tests/accountd-reply-host-test.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	-o "$OUT/reply-oauth"
# shellcheck disable=SC2086
"$CC" $FLAGS -DTARGET_APPLE $INCLUDES "$ROOT/tests/accountd-reply-host-test.c" \
	-o "$OUT/reply-apple"

failed=0
run_target() {
	name=$1
	bin=$2
	log="$OUT/$name.log"
	if ! timeout 60 env ASAN_OPTIONS=detect_leaks=1 "$bin" "$PER" > "$log" 2>&1; then
		cat "$log"
		echo "$name: failed"
		failed=$((failed + 1))
		return
	fi
	cat "$log"
	if grep -qE 'ERROR: AddressSanitizer|ERROR: LeakSanitizer|runtime error:' "$log"; then
		echo "$name: sanitizer reported"
		failed=$((failed + 1))
	fi
}

run_target https "$OUT/reply-https"
run_target oauth "$OUT/reply-oauth"
run_target apple "$OUT/reply-apple"

if [ "$failed" -ne 0 ]; then
	echo "accountd-reply: FAIL ($failed)"
	exit 1
fi
echo "accountd-reply: PASS"
