#!/bin/sh
# Builds and runs tests/mail-parts-host-test.c against the reader of the
# parts of a message (mailer/parts.c).
#
#   sh tests/mail-parts-host-test.sh [OUTDIR]
#
# The last line is `mail-parts: PASS` or `mail-parts: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/mail-parts}
CC=${CC:-cc}
MAILER=$ROOT/userland/desktop/mailer

mkdir -p "$OUT" || exit 2
export TMPDIR="$OUT"

$CC -std=c11 -D_DEFAULT_SOURCE -g -O2 -Wall -Wextra -Werror \
	-I"$ROOT" -I"$ROOT/apps/keiland/include" \
	"$ROOT/tests/mail-parts-host-test.c" \
	"$MAILER/mime.c" \
	"$MAILER/jis.c" \
	"$MAILER/code.c" \
	"$MAILER/compose.c" \
	"$MAILER/parts.c" \
	-o "$OUT/mail-parts-host-test" || exit 2

exec timeout 300 "$OUT/mail-parts-host-test" "$OUT"
