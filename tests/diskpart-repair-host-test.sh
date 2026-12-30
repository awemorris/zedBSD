#!/bin/sh
# Builds and runs tests/diskpart-repair-host-test.c with ASan and UBSan: the
# order of dp_write's writes, the judging of a GPT's two copies, the repair of
# one from the other, its failures, a stop at every point of its writing, and
# the repair command's arguments, report and runs over a fake device.  The
# disks are memory, so no device is opened; only OUTDIR is written.
#   sh tests/diskpart-repair-host-test.sh [OUTDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-"$ROOT/build/tmp/diskpart-repair"}
CC=${CC:-clang}

cd "$ROOT"
mkdir -p "$OUT" "$ROOT/build/tmp"
OUT=$(cd "$OUT" && pwd)
TMPDIR="$ROOT/build/tmp"
export TMPDIR
"$CC" -std=c99 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. -Iinclude \
	-o "$OUT/diskpart-repair-host-test" \
	tests/diskpart-repair-host-test.c \
	userland/base/diskpart/table.c
status=0
"$OUT/diskpart-repair-host-test" "$OUT" > "$OUT/result.log" 2>&1 || status=$?
cat "$OUT/result.log"
exit "$status"
