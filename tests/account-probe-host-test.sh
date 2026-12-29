#!/bin/sh
# Builds and runs tests/account-probe-host-test.c (including
# userland/tests/account-probe/main.c unchanged) under AddressSanitizer and
# UndefinedBehaviorSanitizer.  Never touches host /run, /var/db, useradd or
# userdel; all temporary test files stay inside a fresh directory under OUTDIR.
#
#   sh tests/account-probe-host-test.sh [OUTDIR]
#
# Nothing is removed.  The last line is "account-probe-host: PASS" or
# "account-probe-host: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-"$ROOT/build/tmp/account-probe-host-test"}
CC=${CC:-cc}
mkdir -p "$OUT"

"$CC" -std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$ROOT" -I"$ROOT/include" \
	"$ROOT/tests/account-probe-host-test.c" \
	"$ROOT/userland/desktop/accountd/protocol.c" \
	-o "$OUT/account-probe-host-test" ||
	{ echo "account-probe-host: FAIL (build)"; exit 1; }

RUN_DIR=$(mktemp -d "$OUT/run.XXXXXX") ||
	{ echo "account-probe-host: FAIL (mktemp)"; exit 1; }
timeout 60 "$OUT/account-probe-host-test" "$RUN_DIR"
