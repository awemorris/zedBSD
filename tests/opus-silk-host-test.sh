#!/bin/sh
# Builds and runs tests/opus-silk-host-test.c: the sound of SILK in libmedia's
# Opus decoder (the synthesis filters, the conversion to 48 kHz, the state from
# frame to frame), against values worked out from the format, the public test
# vectors' decoded sound and damaged input, under ASan and UBSan.
# OPUS_VECTORS names a directory of the public test vectors (testvectorNN.bit
# and .dec); without it the vectors are skipped.
#
#   sh tests/opus-silk-host-test.sh [OUTDIR]
#
# The last line is `opus-silk-host-test: PASS (N checks)` or FAIL; exits 2 if
# it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/opus-silk-host-test}
CC=${CC:-cc}
name=opus-silk-host-test

mkdir -p "$OUT" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2

cd "$ROOT" || exit 2
M=userland/desktop/libmedia
sources="tests/opus-silk-host-test.c tests/opus-vector.c $M/opus/opus-range.c $M/opus/opus-packet.c $M/opus/opus-silk-tables.c $M/opus/opus-silk-lpc.c $M/opus/opus-silk-read.c $M/opus/opus-silk.c $M/opus/opus-silk-synth.c $M/opus/opus-silk-resample.c"
"$CC" -std=gnu17 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I. -I$M \
    $sources -lm -o "$OUT/$name" || { echo "$name: FAIL (build)"; exit 2; }

timeout 900 "$OUT/$name"
