#!/bin/sh
# Builds and runs tests/flac-reader-host-test.c: the container readers
# (mediafile) on FLAC files that ffmpeg makes, under ASan and UBSan: the
# compression levels, block sizes, sample sizes, channel counts and rates, the
# packets and their times against ffprobe, seeks, and files the test builds,
# damages or cuts.
#
#   sh tests/flac-reader-host-test.sh [OUTDIR]
#
# The last line is `flac-reader-host-test: PASS (N checks)` or FAIL; exits 2 if
# it cannot build.  Needs ffmpeg and ffprobe.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/flac-reader-host-test}
CC=${CC:-cc}
name=flac-reader-host-test

mkdir -p "$OUT/inc/uapi" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2
cp "$ROOT"/include/uapi/*.h "$OUT/inc/uapi/" || exit 2
work=$(mktemp -d "$OUT/run.XXXXXX") || exit 2
list="$work/list"
: > "$list"

# encode NAME RATE CHANNELS SECONDS FORMAT OPTIONS...: a tone and noise, and ffprobe's packets of it.
encode() {
	file=$1
	rate=$2
	channels=$3
	seconds=$4
	format=$5
	shift 5
	ffmpeg -v error -y -f lavfi -i "sine=frequency=440:sample_rate=$rate:duration=$seconds" \
	    -f lavfi -i "anoisesrc=sample_rate=$rate:duration=$seconds:amplitude=0.3:seed=7" \
	    -filter_complex "[0][1]amix=inputs=2,aformat=sample_fmts=$format" -ac "$channels" \
	    -c:a flac -ar "$rate" -sample_fmt "$format" "$@" "$work/$file" || exit 2
	ffprobe -v error -select_streams a -show_entries packet=pts,size,pos -of csv=p=0 "$work/$file" \
	    > "$work/$file.probe" || exit 2
	echo "$file $rate $channels $((rate * seconds))" >> "$list"
}

# Every compression level.
for level in 0 1 2 3 4 5 6 7 8 9 10 11 12; do
	encode "level-$level.flac" 44100 2 3 s16 -compression_level "$level"
done

# Block sizes, sample sizes, channel counts and rates.
for size in 16 192 1024 4096 16384 65535; do
	encode "block-$size.flac" 44100 2 3 s16 -frame_size "$size"
done
encode bits-24.flac 96000 2 3 s32
for channels in 1 2 3 4 5 6 7 8; do
	encode "channels-$channels.flac" 48000 "$channels" 2 s16
done
for rate in 8000 11025 22050 32000 88200 176400 192000; do
	encode "rate-$rate.flac" "$rate" 2 2 s16
done
encode long.flac 44100 2 60 s16
encode long-24.flac 96000 6 30 s32

cd "$ROOT" || exit 2
M=userland/desktop/mediafile
sources="tests/flac-reader-host-test.c $(ls $M/*.c) userland/desktop/libmedia/flac/flac-header.c userland/desktop/libmedia/mp3/mp3-header.c userland/desktop/libmedia/media-os-posix.c"
"$CC" -std=gnu17 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-format-truncation \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I"$OUT/inc" -I. -Iuserland/desktop/libmedia \
    $sources -o "$OUT/$name" || { echo "$name: FAIL (build)"; exit 2; }

timeout 900 "$OUT/$name" "$work"
