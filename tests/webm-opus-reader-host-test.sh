#!/bin/sh
# Builds and runs tests/webm-opus-reader-host-test.c: the container readers
# (mediafile) on the Opus and VP9 of WebM and MP4, under ASan and UBSan: the
# codec delay and the seek pre-roll, the laced blocks' times, the colour
# numbers, the Opus header made from an MP4's box, times at the ends of 64
# bits, files that ffmpeg makes compared with ffprobe, and files the test
# builds, damages or cuts.
#
#   sh tests/webm-opus-reader-host-test.sh [OUTDIR]
#
# The last line is `webm-opus-reader-host-test: PASS (N checks)` or FAIL; exits
# 2 if it cannot build.  Needs ffmpeg and ffprobe with libopus and libvpx.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/webm-opus-reader-host-test}
CC=${CC:-cc}
name=webm-opus-reader-host-test

mkdir -p "$OUT/inc/uapi" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2
cp "$ROOT"/include/uapi/*.h "$OUT/inc/uapi/" || exit 2
work=$(mktemp -d "$OUT/run.XXXXXX") || exit 2

# probe FILE STREAM: ffprobe's times of a stream's packets.
probe() {
	ffprobe -v error -select_streams "$2" -show_entries packet=pts_time -of csv=p=0 "$work/$1" \
	    > "$work/$1.probe" || exit 2
}

# tone NAME SECONDS OPTIONS...: a sound file of a tone.
tone() {
	file=$1
	seconds=$2
	shift 2
	ffmpeg -v error -y -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=$seconds" -ac 2 "$@" "$work/$file" || exit 2
	probe "$file" a
}

# picture NAME OPTIONS...: two seconds of a VP9 test picture with its colour.
picture() {
	file=$1
	shift
	ffmpeg -v error -y -f lavfi -i "testsrc2=size=64x64:rate=10:duration=2" \
	    -vf "scale=out_color_matrix=bt2020:out_range=pc,format=yuv420p" \
	    -c:v libvpx-vp9 -colorspace bt2020nc -color_range pc -b:v 100k "$@" "$work/$file" || exit 2
	probe "$file" v
}

tone opus.webm 12 -c:a libopus -f webm -cluster_time_limit 100
tone opus.mp4 3 -c:a libopus -f mp4
tone opus.ogg 3 -c:a libopus -f ogg
picture vp9.webm -f webm
picture vp9.mp4 -f mp4

cd "$ROOT" || exit 2
M=userland/desktop/mediafile
sources="tests/webm-opus-reader-host-test.c tests/webm-build.c $(ls $M/*.c) userland/desktop/libmedia/mp3/mp3-header.c userland/desktop/libmedia/flac/flac-header.c userland/desktop/libmedia/media-os-posix.c"
"$CC" -std=gnu17 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-format-truncation \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I"$OUT/inc" -I. -Iuserland/desktop/libmedia \
    $sources -o "$OUT/$name" || { echo "$name: FAIL (build)"; exit 2; }

timeout 900 "$OUT/$name" "$work"
