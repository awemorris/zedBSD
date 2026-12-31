#!/bin/sh
# Builds and runs tests/opus-celt-host-test.c: the band shapes and the
# synthesis of the CELT layer of libmedia's Opus decoder, under ASan and UBSan.
# OPUS_VECTORS names a directory of the public test vectors (testvectorNN.bit
# and .dec); without it the vectors are skipped.
#
#   sh tests/opus-celt-host-test.sh [OUTDIR]
#
# The last line is `opus-celt-host-test: PASS (N checks)` or FAIL; exits 2 if
# it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/opus-celt-host-test}
CC=${CC:-cc}
name=opus-celt-host-test

mkdir -p "$OUT" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2

cd "$ROOT" || exit 2
M=userland/desktop/libmedia
sources="tests/opus-celt-host-test.c tests/opus-vector.c $M/media-os-posix.c $M/opus/opus-celt.c $M/opus/opus-celt-bits.c $M/opus/opus-celt-tables.c $M/opus/opus-range.c $M/opus/opus-packet.c"
"$CC" -std=gnu17 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I. -I$M -I$M/opus \
    $sources -lm -ldl -lpthread -o "$OUT/$name" || { echo "$name: FAIL (build)"; exit 2; }

timeout 900 "$OUT/$name"
