#!/bin/sh
# Builds and runs tests/mp3-reader-host-test.c: the container readers
# (mediafile) on MP3 files that ffmpeg's LAME makes, under ASan and UBSan:
# every sampling rate, constant and variable bit rates, with and without the
# Xing record, ID3v2 and ID3v1 tags, the packets and their times against
# ffprobe, seeks, and files the test itself damages or cuts.
#
#   sh tests/mp3-reader-host-test.sh [OUTDIR]
#
# The last line is `mp3-reader-host-test: PASS (N checks)` or FAIL; exits 2 if
# it cannot build.  Needs ffmpeg and ffprobe with libmp3lame.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/mp3-reader-host-test}
CC=${CC:-cc}
name=mp3-reader-host-test

mkdir -p "$OUT/inc/uapi" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2
cp "$ROOT"/include/uapi/*.h "$OUT/inc/uapi/" || exit 2
work=$(mktemp -d "$OUT/run.XXXXXX") || exit 2
list="$work/list"
: > "$list"

# encode NAME RATE CHANNELS SECONDS OPTIONS...: a tone and noise, and ffprobe's packets of it.
encode() {
	file=$1
	rate=$2
	channels=$3
	seconds=$4
	shift 4
	layout=stereo
	[ "$channels" -eq 1 ] && layout=mono
	ffmpeg -v error -y -f lavfi -i "sine=frequency=440:sample_rate=$rate:duration=$seconds" \
	    -f lavfi -i "anoisesrc=sample_rate=$rate:duration=$seconds:amplitude=0.3:seed=7" \
	    -filter_complex "[0][1]amix=inputs=2,aformat=channel_layouts=$layout" \
	    -c:a libmp3lame -ar "$rate" "$@" "$work/$file" || exit 2
	ffprobe -v error -select_streams a -show_entries packet=pts_time,size -of csv=p=0 "$work/$file" \
	    > "$work/$file.probe" || exit 2
	echo "$file $rate $channels $((rate * seconds))" >> "$list"
}

# Every sampling rate, constant (CBR) and variable (VBR).
for rate in 44100 48000 32000; do
	encode "cbr-$rate.mp3" "$rate" 2 3 -b:a 128k
	encode "vbr-$rate.mp3" "$rate" 2 3 -q:a 4
done
for rate in 22050 24000 16000 11025 12000; do
	encode "cbr-$rate.mp3" "$rate" 2 3 -b:a 64k
	encode "vbr-$rate.mp3" "$rate" 2 3 -q:a 4
done
encode cbr-8000.mp3 8000 2 3 -b:a 32k
encode vbr-8000.mp3 8000 2 3 -q:a 4
encode mono.mp3 44100 1 3 -b:a 96k
encode noxing.mp3 44100 2 3 -b:a 128k -write_xing 0
encode noxing-vbr.mp3 44100 2 3 -q:a 4 -write_xing 0
encode id3v23.mp3 44100 2 3 -b:a 128k -id3v2_version 3 -metadata title="A Title" -metadata artist="An Artist"
encode id3v24.mp3 48000 2 3 -b:a 192k -id3v2_version 4 -metadata title="A Title"
encode id3v1.mp3 44100 2 3 -b:a 128k -write_id3v1 1 -metadata title="Old Tag"
encode noid3.mp3 44100 2 3 -b:a 128k -id3v2_version 0
encode long.mp3 44100 2 30 -b:a 128k
encode long-vbr.mp3 44100 2 30 -q:a 4

cd "$ROOT" || exit 2
M=userland/desktop/mediafile
sources="tests/mp3-reader-host-test.c $(ls $M/*.c) userland/desktop/libmedia/mp3/mp3-header.c userland/desktop/libmedia/flac/flac-header.c userland/desktop/libmedia/media-os-posix.c"
"$CC" -std=gnu17 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-format-truncation \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I"$OUT/inc" -I. -Iuserland/desktop/libmedia \
    $sources -o "$OUT/$name" || { echo "$name: FAIL (build)"; exit 2; }

timeout 900 "$OUT/$name" "$work"
