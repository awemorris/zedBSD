#!/bin/sh
# Builds tests/accountd-protocol-host-test.c with the account daemon's protocol
# module under AddressSanitizer and UndefinedBehaviorSanitizer, and runs it.
#
#   sh tests/accountd-protocol-host-test.sh OUTDIR
#
# Nothing is removed.  The last line is "accountd-protocol: PASS" or
# "accountd-protocol: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
if [ $# -ne 1 ]; then
	echo "usage: $0 OUTDIR" >&2
	exit 2
fi
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=$1
CC=${CC:-cc}
mkdir -p "$OUT"

"$CC" -std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$ROOT" "$ROOT/tests/accountd-protocol-host-test.c" "$ROOT/userland/desktop/accountd/protocol.c" \
	-o "$OUT/accountd-protocol-host-test"
timeout 60 "$OUT/accountd-protocol-host-test"
