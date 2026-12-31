#!/bin/sh
# Builds and runs tests/music-tags-host-test.c: Music's reading of MP3 and
# FLAC tags (tags.c, tags-id3.c, tags-flac.c) and its collection (library.c),
# under ASan and UBSan, on files that ffmpeg tags and on tags the test builds.
#
#   sh tests/music-tags-host-test.sh [OUTDIR]
#
# The last line is `music-tags-host-test: PASS (N checks)` or FAIL; exits 2
# if it cannot build.  Needs ffmpeg.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/music-tags-host-test}
CC=${CC:-cc}
name=music-tags-host-test

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2
work=$(mktemp -d "$OUT/run.XXXXXX") || exit 2

ffmpeg -v error -y -f lavfi -i color=c=red:s=16x16 -frames:v 1 "$work/cover.png" || exit 2
ffmpeg -v error -y -f lavfi -i color=c=blue:s=16x16 -frames:v 1 "$work/cover.jpg" || exit 2
tone="aevalsrc='0.3*sin(2*PI*440*t)|0.3*sin(2*PI*550*t)':s=44100:d=1:c=stereo"

# tagged NAME VERSION COVER
tagged() {
	ffmpeg -v error -y -f lavfi -i "$tone" -i "$work/$3" -map 0:a -map 1:v -c:a libmp3lame -b:a 128k -c:v copy \
	    -metadata title="日本語の題 é 𠮷" -metadata artist="歌手 é" -metadata album_artist="Ensemble" \
	    -metadata album="アルバム" -metadata track="3/12" -metadata:s:v comment="Cover (front)" \
	    -id3v2_version "$2" -write_id3v1 1 "$work/$1" || exit 2
}

tagged v23.mp3 3 cover.png
tagged v24.mp3 4 cover.jpg
ffmpeg -v error -y -f lavfi -i "$tone" -c:a libmp3lame -b:a 128k -map_metadata -1 -id3v2_version 0 -write_id3v1 0 \
    "$work/plain.mp3" || exit 2

# flactagged NAME COVER
flactagged() {
	ffmpeg -v error -y -f lavfi -i "$tone" -i "$work/$2" -map 0:a -map 1:v -c:a flac -c:v copy -disposition:v attached_pic \
	    -metadata TITLE="日本語の題 é 𠮷" -metadata ARTIST="歌手 é" -metadata ALBUMARTIST="Ensemble" \
	    -metadata ALBUM="アルバム" -metadata TRACKNUMBER="3/12" -metadata:s:v comment="Cover (front)" "$work/$1" || exit 2
}

flactagged tagged.flac cover.png
flactagged jpeg.flac cover.jpg
ffmpeg -v error -y -f lavfi -i "$tone" -c:a flac -map_metadata -1 "$work/plain.flac" || exit 2

cd "$ROOT" || exit 2
U=userland/desktop
timeout 300 "$CC" -std=gnu17 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-format-truncation \
	-fsanitize=address,undefined -fno-sanitize-recover=all -ffunction-sections -fdata-sections -Wl,--gc-sections \
	-I"$OUT/inc" -I. -I$U/music -I$U/libmedia \
	tests/$name.c $U/music/library.c $U/music/tags.c $U/music/tags-id3.c $U/music/tags-flac.c \
	$U/mediafile/*.c $U/libmedia/mp3/mp3-header.c $U/libmedia/flac/flac-header.c $U/libmedia/media-os-posix.c -lpthread -lm -o "$OUT/$name" || { echo "$name: FAIL (build)"; exit 2; }

timeout 600 "$OUT/$name" "$work"
