#!/bin/sh
# Builds and runs tests/libz-deflate-host-test.c and checks libz's deflate against other
# programs.
#
#   sh tests/libz-deflate-host-test.sh [WORKDIR [OLD_DEFLATE_C]]
#
# 1. The unit test (round trips through libz's inflate at every cut, flushes, return values,
#    compressBound).
# 2. The streams it dumps are read by python's zlib: the zlib and the raw ones must expand to the data.
# 3. With OLD_DEFLATE_C (a deflate.c of before the streaming one, which keeps the whole input and ends a block
#    only at 16384 symbols), the streaming one built with DEFLATE_BLOCK_BYTES=4227073 gives the same bytes.
# 4. With LARGE=1: the 4.5 GiB stream through small buffers in under 16 MiB (a few minutes).
#
# WORKDIR defaults to build/tmp/libz-deflate and is reused.  The last line is
# `libz-deflate-host-test: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libz-deflate}
OLD=${2:-}
LIB=$ROOT/userland/base/libz
DEFLATE_C=${DEFLATE_C:-$LIB/deflate.c}
mkdir -p "$WORK/inc"
ln -sfn "$ROOT/include/libc/zlib" "$WORK/inc/zlib"
fail=0

CFLAGS="-std=c11 -O2 -Wall -Wextra -Werror -I $WORK/inc"

# 1. The unit test.
cc $CFLAGS "$ROOT/tests/libz-deflate-host-test.c" "$LIB/inflate.c" "$LIB/inflate-huffman.c" "$DEFLATE_C" "$LIB/checksum.c" -o "$WORK/t" || exit 2
if "$WORK/t"; then echo "ok   unit test"; else echo "FAIL unit test"; fail=1; fi

# 2. The streams read by another zlib.
mkdir -p "$WORK/dump"
"$WORK/t" --dump "$WORK/dump" > /dev/null
"${PYTHON:-/usr/bin/python3}" -I - "$WORK/dump" <<'PY' || fail=1
import os, sys, zlib
d = sys.argv[1]
count = 0
bad = 0
for name in sorted(os.listdir(d)):
	if not name.endswith(".data"):
		continue
	stem = name[:-5]
	data = open(os.path.join(d, name), "rb").read()
	z = open(os.path.join(d, stem + ".zlib"), "rb").read()
	r = open(os.path.join(d, stem + ".raw"), "rb").read()
	count += 1
	try:
		o = zlib.decompressobj()
		out = o.decompress(z) + o.flush()
		ok = out == data and o.eof and not o.unused_data
		o = zlib.decompressobj(-15)
		out = o.decompress(r) + o.flush()
		ok = ok and out == data and o.eof and not o.unused_data
	except zlib.error as e:
		ok = False
	if not ok:
		bad += 1
		print("FAIL python zlib cannot read", stem)
print("%s python zlib read %d dumped data sets (%d bad)" % ("ok  " if bad == 0 else "FAIL", count, bad))
sys.exit(1 if bad else 0)
PY

# 3. The same bytes as the deflate that kept the whole input.
if [ -n "$OLD" ]; then
	cc $CFLAGS "$ROOT/tests/libz-deflate-host-test.c" "$LIB/inflate.c" "$LIB/inflate-huffman.c" "$OLD" "$LIB/checksum.c" -o "$WORK/t-old" || exit 2
	cc $CFLAGS -DDEFLATE_BLOCK_BYTES=4227073U "$ROOT/tests/libz-deflate-host-test.c" "$LIB/inflate.c" "$LIB/inflate-huffman.c" "$DEFLATE_C" "$LIB/checksum.c" -o "$WORK/t-golden" || exit 2
	mkdir -p "$WORK/dump-old" "$WORK/dump-golden"
	"$WORK/t-old" --dump "$WORK/dump-old" > /dev/null
	"$WORK/t-golden" --dump "$WORK/dump-golden" > /dev/null
	if diff -rq "$WORK/dump-old" "$WORK/dump-golden" > "$WORK/golden.diff"; then
		echo "ok   golden: $(ls "$WORK/dump-old" | wc -l) files identical to the old deflate's"
	else
		echo "FAIL golden: the output differs from the old deflate's"; head -5 "$WORK/golden.diff"; fail=1
	fi
fi

# 4. The large stream.
if [ "${LARGE:-0}" = 1 ]; then
	if "$WORK/t" --large; then echo "ok   large"; else echo "FAIL large"; fail=1; fi
fi

if [ $fail -eq 0 ]; then echo "libz-deflate-host-test: PASS"; else echo "libz-deflate-host-test: FAIL"; exit 1; fi
