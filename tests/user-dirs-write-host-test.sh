#!/bin/sh
# Builds and runs tests/user-dirs-write-host-test.c, the host check of
# userland/desktop/user-dirs-write.c, under ASan and UBSan.
#
#   sh tests/user-dirs-write-host-test.sh [OUTDIR]
#
# The last line is `user-dirs-write-host-test: PASS` or `FAIL (N)`; exits 2
# if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/user-dirs-write-host-test}
CC=${CC:-cc}

mkdir -p "$OUT" || exit 2
cd "$ROOT" || exit 2
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"

timeout 120 "$CC" -std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror -Wdeclaration-after-statement $SAN -I. \
	userland/desktop/user-dirs-write.c tests/user-dirs-write-host-test.c \
	-o "$OUT/user-dirs-write-host-test" || exit 2

work_dir=$(mktemp -d "$OUT/run.XXXXXX") || exit 2
exec timeout 120 "$OUT/user-dirs-write-host-test" "$work_dir"
