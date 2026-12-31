#!/bin/sh
# Builds and runs tests/libzstd-host-test.c against libzstd and checks it against
# the zstd command (the oracle; its output is never the source of an expected value of the hand-written frames).
#
#   sh tests/libzstd-host-test.sh [WORKDIR]
#
# 1. The checksum, the hand-written frames and the refusals (both builds: -O2 -Wall -Wextra -Werror, and
#    AddressSanitizer with UndefinedBehaviorSanitizer).
# 2. Incompressible input the zstd command keeps in raw blocks, decoded in pieces of several sizes.
# 3. Every truncation of frames the zstd command makes.
# 4. A compressed block is refused (not read yet).
#
# WORKDIR defaults to build/tmp/zstd-host and is reused.  The last line is `libzstd-host-test: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/zstd-host}
LIB=$ROOT/userland/base/libzstd
PY=${PYTHON:-/usr/bin/python3}
ZSTD=${ZSTD:-/usr/bin/zstd}
CC=${CC:-cc}
export ZEDBSD_DIRECT_PYTHON=1
mkdir -p "$WORK/inc" "$WORK/data"
ln -sfn "$ROOT/include/libc/zstd" "$WORK/inc/zstd"
fail=0

SOURCES="$ROOT/tests/libzstd-host-test.c $LIB/stream.c $LIB/block.c $LIB/hash.c"
INCLUDES="-I $WORK/inc -I $LIB"
WRAP="-Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free"

$CC -std=c99 -O2 -g -Wall -Wextra -Werror $INCLUDES $SOURCES $WRAP -o "$WORK/t" || exit 2
$CC -std=c99 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all $INCLUDES $SOURCES $WRAP -o "$WORK/t-asan" || exit 2

# 1. The tests in the program.
for variant in t t-asan; do
	if timeout 300 "$WORK/$variant" > "$WORK/$variant.out" 2>&1 && tail -n 1 "$WORK/$variant.out" | grep -q 'PASS$'; then
		echo "ok   1 hand-written tests ($variant)"
	else
		echo "FAIL 1 hand-written tests ($variant)"
		head -n 40 "$WORK/$variant.out"
		fail=1
	fi
done

# The inputs: random bytes (raw blocks) and text.
"$PY" -I - "$WORK/data" <<'PY'
import random, sys
data = sys.argv[1]
rng = random.Random(1)
open(data + "/random100k", "wb").write(rng.randbytes(100 * 1000))
open(data + "/random1m", "wb").write(rng.randbytes(1000 * 1000))
open(data + "/random300", "wb").write(rng.randbytes(300))
open(data + "/random20k", "wb").write(rng.randbytes(20000))
PY
cat "$ROOT"/userland/base/libz/*.c > "$WORK/data/text"

# one NAME EXPECTED FRAME IN_STEP OUT_STEP LOG: decodes with both builds and compares.
one() {
	name=$1
	expected=$2
	frame=$3
	for variant in t t-asan; do
		if timeout 600 "$WORK/$variant" --stream "$frame" "$WORK/data/out" "$4" "$5" "$6" 2> "$WORK/data/err" && cmp -s "$expected" "$WORK/data/out"; then
			:
		else
			echo "FAIL $name ($variant, in $4 out $5)"
			tail -n 5 "$WORK/data/err"
			fail=1
		fi
	done
}

# 2. Raw blocks.
count=0
for input in random100k random1m; do
	"$ZSTD" -q -f -19 --no-check "$WORK/data/$input" -o "$WORK/data/$input.19.zst"
	"$ZSTD" -q -f "$WORK/data/$input" -o "$WORK/data/$input.check.zst"
	for frame in "$WORK/data/$input.19.zst" "$WORK/data/$input.check.zst"; do
		for in_step in 1 7 0; do
			for out_step in 1 1000 0; do
				one "2 raw $input" "$WORK/data/$input" "$frame" $in_step $out_step 0
				count=$((count + 1))
			done
		done
	done
done
echo "     2 raw blocks: $count combinations"

# 3. Every truncation.
for input in random300 random20k; do
	"$ZSTD" -q -f "$WORK/data/$input" -o "$WORK/data/$input.zst"
	for variant in t t-asan; do
		if [ $variant = t-asan ] && [ $input = random20k ]; then
			continue
		fi
		if timeout 600 "$WORK/$variant" --cut "$WORK/data/$input.zst" "$WORK/data/$input" > "$WORK/data/cut.out" 2>&1; then
			echo "ok   3 cuts of $input ($variant)"
		else
			echo "FAIL 3 cuts of $input ($variant)"
			head -n 20 "$WORK/data/cut.out"
			fail=1
		fi
	done
done

# 4. A compressed block is refused.
"$ZSTD" -q -f -3 "$WORK/data/text" -o "$WORK/data/text.zst"
if "$WORK/t" --stream "$WORK/data/text.zst" "$WORK/data/out" 0 0 0 2> "$WORK/data/err"; then
	echo "FAIL 4 a compressed block was accepted"
	fail=1
elif grep -q 'compressed block' "$WORK/data/err" || grep -q 'not supported' "$WORK/data/err"; then
	echo "ok   4 compressed block refused"
else
	echo "FAIL 4 a compressed block was refused for another reason"
	cat "$WORK/data/err"
	fail=1
fi

if [ "$fail" -eq 0 ]; then
	echo "libzstd-host-test: PASS"
else
	echo "libzstd-host-test: FAIL"
	exit 1
fi
