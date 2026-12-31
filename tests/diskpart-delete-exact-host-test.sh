#!/bin/sh
# Builds and runs tests/diskpart-delete-exact-host-test.c with ASan and UBSan.
#   sh tests/diskpart-delete-exact-host-test.sh [OUTDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-"$ROOT/build/tmp/diskpart-delete-exact"}
CC=${CC:-clang}

cd "$ROOT"
mkdir -p "$OUT" "$ROOT/build/tmp"
TMPDIR="$ROOT/build/tmp"
export TMPDIR
"$CC" -std=c99 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. -Iinclude \
	-o "$OUT/diskpart-delete-exact-host-test" \
	tests/diskpart-delete-exact-host-test.c \
	userland/base/diskpart/table.c
status=0
"$OUT/diskpart-delete-exact-host-test" "$OUT" > "$OUT/result.log" 2>&1 || status=$?
cat "$OUT/result.log"
# Each refused batch says which operation the table refused.
refused=$(grep -c '^diskpart: batch operation 1 refused' "$OUT/result.log" || true)
second=$(grep -c '^diskpart: batch operation 2 refused' "$OUT/result.log" || true)
if [ "$refused" -ne 5 ] || [ "$second" -ne 1 ]; then
	echo "diskpart-delete-exact-host-test: FAIL (refusal lines $refused and $second)"
	exit 1
fi
exit "$status"
