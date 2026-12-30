#!/bin/sh
# Builds and runs tests/mail-local-host-test.c against the mail kept on this
# computer (mailsync/local.c), under ASan and UBSan.
#
#   sh tests/mail-local-host-test.sh [OUTDIR]
#
# The last line is `mail-local: PASS` or `mail-local: FAIL (N)`; exits 2 if it
# cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/mail-local}
case "$OUT" in
	/*) ;;
	*) OUT="$PWD/$OUT" ;;
esac
CC=${CC:-cc}

mkdir -p "$OUT/run" || exit 2
export TMPDIR="$OUT"

# include/libc is searched last: only <sha2.h> is found there.
timeout 300 "$CC" -std=c11 -D_GNU_SOURCE -DMB_LOCAL_TEST_HOOKS -g -O1 -Wall -Wextra -Werror \
	-Wdeclaration-after-statement -Wno-format-truncation -fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$ROOT" -idirafter "$ROOT/include/libc" \
	"$ROOT/tests/mail-local-host-test.c" \
	"$ROOT/userland/desktop/mailsync/local.c" \
	"$ROOT/src/libc/openbsd-sha2.c" \
	-o "$OUT/mail-local-host-test" || exit 2

# Each part makes its HOME in a fresh directory.
RUN=$(mktemp -d "$OUT/run/XXXXXX") || exit 2
exec timeout 300 "$OUT/mail-local-host-test" "$RUN"
