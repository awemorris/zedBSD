#!/bin/sh
# Builds and runs tests/opus-celt-head-host-test.c: the reading of the energy,
# the time-frequency changes and the bit allocation of the CELT layer of
# libmedia's Opus decoder, under ASan and UBSan.  OPUS_GOLDEN names a directory
# of values computed from the specification for the public test vectors
# (celt-head-NN.txt, a frame on each line); without it they are skipped.
#
#   sh tests/opus-celt-head-host-test.sh [OUTDIR]
#
# The last line is `opus-celt-head-host-test: PASS (N checks)` or FAIL; exits 2
# if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/opus-celt-head-host-test}
CC=${CC:-cc}
name=opus-celt-head-host-test

mkdir -p "$OUT" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2

cd "$ROOT" || exit 2
M=userland/desktop/libmedia
sources="tests/opus-celt-head-host-test.c $M/opus/opus-celt-tables.c $M/opus/opus-range.c"
"$CC" -std=gnu17 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I. -I$M -I$M/opus \
    $sources -lm -o "$OUT/$name" || { echo "$name: FAIL (build)"; exit 2; }

timeout 900 "$OUT/$name"
