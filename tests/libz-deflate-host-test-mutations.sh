#!/bin/sh
# Mutation check of tests/libz-deflate-host-test.c: each mutation breaks one rule of
# userland/base/libz/deflate.c in a copy, and the unit test must fail on it.
#
#   sh tests/libz-deflate-host-test-mutations.sh [WORKDIR]
#
# WORKDIR defaults to build/tmp/libz-deflate-mut and is reused.  The last line is
# `libz-deflate-host-test-mutations: PASS` when every mutation was caught, else FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libz-deflate-mut}
LIB=$ROOT/userland/base/libz
mkdir -p "$WORK/inc"
ln -sfn "$ROOT/include/libc/zlib" "$WORK/inc/zlib"
missed=0
count=0

# mutate NAME OLD NEW: runs the unit test against a copy of deflate.c with OLD (which must occur once) replaced by NEW.
mutate() {
	name=$1
	"${PYTHON:-/usr/bin/python3}" -I - "$LIB/deflate.c" "$WORK/mutant.c" "$2" "$3" <<'PY' || { echo "FAIL $name: the text to change was not found once"; missed=$((missed + 1)); return; }
import sys
src, dst, old, new = sys.argv[1:5]
text = open(src).read()
if text.count(old) != 1:
	sys.exit(1)
open(dst, "w").write(text.replace(old, new))
PY
	count=$((count + 1))
	cc -std=c11 -O2 -Wall -Wextra -I "$WORK/inc" "$ROOT/tests/libz-deflate-host-test.c" "$LIB/inflate.c" "$LIB/inflate-huffman.c" "$WORK/mutant.c" "$LIB/checksum.c" -o "$WORK/mutant" || { echo "FAIL $name: does not build"; missed=$((missed + 1)); return; }
	if timeout 600 "$WORK/mutant" > "$WORK/mutant.out" 2>&1; then
		echo "FAIL $name: the test passed"
		missed=$((missed + 1))
	else
		echo "ok   $name: caught ($(grep -c '^FAIL' "$WORK/mutant.out") failed checks)"
	fi
}

# The positions of the hash chains are not shifted when the window slides.
mutate "slide: no correction of the chains" 'state->latest_of_hash[at] -= (uint32_t)shift;' 'state->latest_of_hash[at] = state->latest_of_hash[at];'

# Symbols are made with less than the lookahead ahead of the position.
mutate "no lookahead condition" 'if (!drain && length - position < DEFLATE_AHEAD_NEEDED)
			break;' ''

# A block is written while output of the one before still waits.
mutate "block over waiting output" 'if (state->bits.length > 0U)
			return DEFLATE_WORK_ROOM;' ''

# A full flush leaves the chains as they are.
mutate "full flush keeps the chains" 'if (flush == Z_FULL_FLUSH)
		memset(state->latest_of_hash, 0xff, DEFLATE_BUCKETS * sizeof(*state->latest_of_hash));' ''

# The Adler-32 is not updated.
mutate "no Adler-32 update" 'state->input_adler = adler32(state->input_adler, state->window + state->fill, (uInt)count);' ''

# New input does not make a flush new again.
mutate "flush_done kept" 'state->flush_done = 0;' ''

# A block does not end at the bytes it covers.
mutate "no byte limit of a block" 'else if (position - state->unwritten_from >= DEFLATE_BLOCK_BYTES)
			full = 1;' ''

# The last block is not marked as the last one when it comes with a full block.
mutate "last block never marked in a run" 'if (last_ok && position == length)
				last = 1;' ''

# The same at level 0.
mutate "last block never marked at level 0" 'if (last_ok && state->position == state->fill)
				last = 1;' ''

echo "$count mutations, $missed not caught"
if [ $missed -eq 0 ]; then echo "libz-deflate-host-test-mutations: PASS"; else echo "libz-deflate-host-test-mutations: FAIL"; exit 1; fi
