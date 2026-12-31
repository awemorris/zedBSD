#!/bin/sh
# Builds and runs tests/opus-decode-host-test.c: libmedia's Opus decoder on
# the public test vectors (testvectorNN.bit and .dec, named by OPUS_VECTORS),
# on streams joined from their packets, on empty frames and on damaged
# packets, under ASan and UBSan.  Without OPUS_VECTORS the vectors are skipped.
#
#   sh tests/opus-decode-host-test.sh [OUTDIR]
#
# The last line is `opus-decode-host-test: PASS (N checks)` or FAIL; exits 2 if
# it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/opus-decode-host-test}
CC=${CC:-cc}
name=opus-decode-host-test

mkdir -p "$OUT" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2

cd "$ROOT" || exit 2
M=userland/desktop/libmedia
sources="tests/opus-decode-host-test.c tests/opus-vector.c $M/media-os-posix.c $(ls $M/opus/*.c | grep -v -e opus-decoder.c -e opus-streams.c)"
"$CC" -std=gnu17 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I. -I$M -I$M/opus \
    $sources -lm -ldl -lpthread -o "$OUT/$name" || { echo "$name: FAIL (build)"; exit 2; }

timeout 900 "$OUT/$name"
