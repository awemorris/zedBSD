#!/bin/sh
# Builds and runs tests/mp4-write-host-test.c: the MP4 writer (mediafile/mp4-write.c)
# fed by libmedia's software H.264 encoder and AAC encoder, under ASan and UBSan:
# the files before and after the finish against the container reader, ffprobe and
# ffmpeg, files cut anywhere, failing writes and syncs, a file above 4 GiB (a
# sparse file) and the avcC.
#
#   sh tests/mp4-write-host-test.sh [OUTDIR]
#
# The last line is `mp4-write-host-test: PASS (N checks)` or FAIL; exits 2 if it
# cannot build.  Needs ffmpeg and ffprobe.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/mp4-write-host-test}
CC=${CC:-cc}
name=mp4-write-host-test

mkdir -p "$OUT/inc/uapi" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2
cp "$ROOT"/include/uapi/*.h "$OUT/inc/uapi/" || exit 2
work=$(mktemp -d "$OUT/run.XXXXXX") || exit 2

cd "$ROOT" || exit 2
M=userland/desktop/mediafile
L=userland/desktop/libmedia
sources="tests/mp4-write-host-test.c $(ls $M/*.c) $L/encoder.c $L/bits.c $L/media-os-posix.c $L/mp3/mp3-header.c $L/flac/flac-header.c
$L/aac/aac-encode.c $L/aac/aac-huffman.c $L/aac/aac-bands.c
$L/video/vcodec-bitreader.c $L/video/vcodec-nal.c $L/video/vcodec-cabac.c
$L/h264/h264sw-enc.c $L/h264/h264enc-bits.c $L/h264/h264enc-residual.c $L/h264/h264sw-cavlc.c $L/h264/h264sw-mb.c $L/h264/h264sw-tables.c
$L/h265/h265sw-ps.c $L/h265/h265sw-vui.c $L/h265/h265sw-rps.c $L/h265/h265sw-scaling.c"
"$CC" -std=gnu17 -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 -g -O1 -Wall -Wextra -Werror -Wno-format-truncation \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I"$OUT/inc" -I. -I$L \
    $sources -o "$OUT/$name" -lpthread -lm || { echo "$name: FAIL (build)"; exit 2; }

timeout 900 "$OUT/$name" "$work"
