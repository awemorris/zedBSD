#!/bin/sh
# Builds and runs tests/nvrtx-fault-host-test.c against
# src/drivers/gpu/nvrtx/fault.c, plain and with ASan/UBSan.
#
#   sh tests/nvrtx-fault-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# ${TMPDIR:-build/tmp} each run, and its path is printed.  CC (default clang)
# builds it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
BASE=${TMPDIR:-$ROOT/build/tmp}
mkdir -p "$BASE"
WORK=${1:-$(mktemp -d "$BASE/nvrtx-fault.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
FLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Werror -I$ROOT/include -I$ROOT/src"
status=0
for san in plain asan; do
	if [ "$san" = asan ]; then
		extra="-fsanitize=address,undefined -fno-sanitize-recover=all"
	else
		extra=""
	fi
	$CC $FLAGS $extra "$ROOT/tests/nvrtx-fault-host-test.c" -o "$WORK/test-$san" \
	    || { echo "$san: BUILD FAILED"; exit 1; }
	timeout 60 "$WORK/test-$san" || { echo "$san: test FAILED"; status=1; }
done
exit $status
