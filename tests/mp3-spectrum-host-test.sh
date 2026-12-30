#!/bin/sh
# Builds and runs tests/mp3-spectrum-host-test.c: the first half of the MP3
# decoder (the tables, the side information, the reservoir, the Huffman lines,
# requantization and stereo) under ASan and UBSan, on frames the test makes
# bit by bit and on damaged copies of frames ffmpeg's LAME makes.
#
#   sh tests/mp3-spectrum-host-test.sh [OUTDIR]
#
# The last line is `mp3-spectrum-host-test: PASS (N checks)` or FAIL; exits 2
# if it cannot build.  Needs ffmpeg with libmp3lame.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/mp3-spectrum-host-test}
CC=${CC:-cc}
name=mp3-spectrum-host-test

mkdir -p "$OUT" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2
work=$(mktemp -d "$OUT/run.XXXXXX") || exit 2

# Streams with attacks (short blocks) at several rates and modes, for the damaged copies.
signal="0.4*sin(2*PI*440*t)+0.4*lt(mod(t,0.23),0.004)*(random(0)*2-1)+0.1*random(1)|0.3*sin(2*PI*660*t)+0.4*lt(mod(t+0.11,0.31),0.004)*(random(0)*2-1)"
encode() {
	file=$1
	rate=$2
	channels=$3
	shift 3
	ffmpeg -v error -y -f lavfi -i "aevalsrc='$signal':s=$rate:d=1:c=stereo" -ac "$channels" \
	    -c:a libmp3lame -ar "$rate" -id3v2_version 0 -write_id3v1 0 "$@" "$work/$file" || exit 2
}
encode joint.mp3 44100 2 -b:a 128k -joint_stereo 1
encode low.mp3 22050 2 -b:a 64k
encode mono.mp3 8000 1 -b:a 24k
encode wide.mp3 48000 2 -b:a 320k

cd "$ROOT" || exit 2
M=userland/desktop/libmedia
sources="tests/mp3-spectrum-host-test.c $M/mp3/mp3-header.c $M/mp3/mp3-tables.c $M/mp3/mp3-frame.c $M/mp3/mp3-lines.c $M/bits.c"
"$CC" -std=gnu17 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I. -I$M \
    $sources -lm -o "$OUT/$name" || { echo "$name: FAIL (build)"; exit 2; }

timeout 900 "$OUT/$name" "$work"
