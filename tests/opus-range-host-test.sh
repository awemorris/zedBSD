#!/bin/sh
# Builds and runs tests/opus-range-host-test.c: the range decoder of libmedia's
# Opus decoder against a range encoder written by RFC 6716 section 5.1, the
# splitting of packets, and the sound comparison of the later tests, under ASan
# and UBSan.  OPUS_VECTORS names a directory of the public test vectors
# (testvectorNN.bit and .dec); without it the vectors are skipped.
#
#   sh tests/opus-range-host-test.sh [OUTDIR]
#
# The last line is `opus-range-host-test: PASS (N checks)` or FAIL; exits 2 if
# it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/opus-range-host-test}
CC=${CC:-cc}
name=opus-range-host-test

mkdir -p "$OUT" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2

cd "$ROOT" || exit 2
M=userland/desktop/libmedia
sources="tests/opus-range-host-test.c tests/opus-vector.c $M/opus/opus-range.c $M/opus/opus-packet.c"
"$CC" -std=gnu17 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I. -I$M \
    $sources -lm -o "$OUT/$name" || { echo "$name: FAIL (build)"; exit 2; }

timeout 900 "$OUT/$name"
