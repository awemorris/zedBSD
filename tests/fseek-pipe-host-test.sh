#!/bin/sh
# Builds and runs tests/fseek-pipe-host-test.c (BUG-778).
#
#   sh tests/fseek-pipe-host-test.sh [SRC [WORKDIR]]
#
# SRC is the posix.c to test (default src/libc/posix.c), WORKDIR is where the
# cut-out functions and the test binary go (default build/tmp/fseek-pipe).
# The last line is `fseek-pipe-host-test: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=${1:-$ROOT/src/libc/posix.c}
WORK=${2:-$ROOT/build/tmp/fseek-pipe}
mkdir -p "$WORK"

# Cuts function NAME (the line before NAME( is its type) out of SRC.
cut_fn() {
	awk -v name="$1" '
		$0 == name "(" { print prev; on = 1 }
		on { print }
		on && /^}$/ { exit }
		{ prev = $0 }' "$SRC" > "$WORK/$1.inc"
	test -s "$WORK/$1.inc" || { echo "cut_fn: $1 not found"; exit 2; }
}
for f in fseek stream_flush_locked stream_write_direct stream_read_direct \
	stream_ensure_buffer fflush fclose fread fwrite; do
	cut_fn "$f"
done

cc -Wall -Wextra -Werror -O1 -g -I"$ROOT/src/libc" \
	-DFSEEK_BODY="\"$WORK/fseek.inc\"" \
	-DFLUSH_BODY="\"$WORK/stream_flush_locked.inc\"" \
	-DWRITE_BODY="\"$WORK/stream_write_direct.inc\"" \
	-DFFLUSH_BODY="\"$WORK/fflush.inc\"" \
	-DFCLOSE_BODY="\"$WORK/fclose.inc\"" \
	-DREAD_BODY="\"$WORK/stream_read_direct.inc\"" \
	-DENSURE_BODY="\"$WORK/stream_ensure_buffer.inc\"" \
	-DFREAD_BODY="\"$WORK/fread.inc\"" \
	-DFWRITE_BODY="\"$WORK/fwrite.inc\"" \
	"$ROOT/tests/fseek-pipe-host-test.c" -o "$WORK/fseek-pipe-host-test"
cd "$WORK"
timeout 60 ./fseek-pipe-host-test
