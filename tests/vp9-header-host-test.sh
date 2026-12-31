#!/bin/sh
# Builds and runs tests/vp9-header-host-test.c: libmedia's VP9 superframe
# split, uncompressed header and reference slots, under ASan and UBSan, on
# headers the test writes bit by bit, on streams ffmpeg's libvpx makes and on
# damaged copies of them.
#
#   sh tests/vp9-header-host-test.sh [OUTDIR]
#
# The last line is `vp9-header-host-test: PASS` or FAIL; exits 2 if it cannot
# build or make the streams.  Needs ffmpeg with libvpx-vp9, and ffprobe.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/vp9-header-host-test}
CC=${CC:-cc}
name=vp9-header-host-test

mkdir -p "$OUT" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2
work=$(mktemp -d "$OUT/run.XXXXXX") || exit 2

cd "$ROOT" || exit 2
M=userland/desktop/libmedia
sources="tests/vp9-header-host-test.c $M/vp9/vp9-header.c $M/vp9/vp9-references.c $M/video/vcodec-bitreader.c"
"$CC" -std=gnu17 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I. \
    $sources -o "$OUT/$name" || { echo "$name: FAIL (build)"; exit 2; }

status=0
timeout 900 "$OUT/$name" unit || status=1

# encode NAME SIZE PIXFMT PASSES OPTIONS...: a VP9 stream with hidden frames.
encode() {
	encode_name=$1
	encode_size=$2
	encode_format=$3
	encode_passes=$4
	shift 4
	set -- -f lavfi -i "testsrc2=s=$encode_size:r=30" -frames:v 40 -pix_fmt "$encode_format" \
	    -c:v libvpx-vp9 -b:v 1M -auto-alt-ref 1 -lag-in-frames 25 "$@"
	if [ "$encode_passes" -eq 2 ]; then
		timeout 900 ffmpeg -v error -y "$@" -pass 1 -passlogfile "$work/$encode_name" -f null /dev/null || exit 2
		timeout 900 ffmpeg -v error -y "$@" -pass 2 -passlogfile "$work/$encode_name" "$work/$encode_name.ivf" || exit 2
	else
		timeout 900 ffmpeg -v error -y "$@" "$work/$encode_name.ivf" || exit 2
	fi
	timeout 300 ffprobe -v error -show_frames -select_streams v -show_entries frame=key_frame,width,height \
	    -of csv=p=0 "$work/$encode_name.ivf" | grep -o '^[01],[0-9]*,[0-9]*' >"$work/$encode_name.probe" || exit 2
	encode_counted=$(timeout 300 ffprobe -v error -count_frames -select_streams v -show_entries stream=nb_read_frames \
	    -of csv=p=0 "$work/$encode_name.ivf" | tr -cd '0-9')
	encode_listed=$(wc -l <"$work/$encode_name.probe")
	[ "$encode_counted" = "$encode_listed" ] ||
		{ echo "$name: FAIL (ffprobe counts $encode_counted frames and lists $encode_listed)"; exit 1; }
}

# run NAME PROFILE DEPTH SUBX SUBY [hidden]: reads the stream's frames, then damaged copies of them.
# libvpx makes hidden frames only in two passes; those streams must have one.
run() {
	timeout 900 "$OUT/$name" stream "$work/$1.ivf" "$work/$1.probe" "$2" "$3" "$4" "$5" >"$work/$1.log" 2>&1 || status=1
	cat "$work/$1.log"
	if [ "${6:-}" = hidden ]; then
		grep -q ' [1-9][0-9]* hidden' "$work/$1.log" || { echo "$name: FAIL ($1 has no hidden frame)"; status=1; }
	fi
	timeout 900 "$OUT/$name" damage "$work/$1.ivf" || status=1
}

encode one-pass 1280x720 yuv420p 1 -deadline good -cpu-used 5 -tile-columns 2 -tile-rows 1
run one-pass 0 8 1 1
encode two-pass 1280x720 yuv420p 2 -deadline good -cpu-used 4 -tile-columns 2
run two-pass 0 8 1 1 hidden
encode keys 642x362 yuv420p 1 -deadline good -cpu-used 5 -g 10
run keys 0 8 1 1
encode tall 1280x720 yuv420p 2 -deadline good -cpu-used 5 -tile-columns 2 -tile-rows 2 -g 12
run tall 0 8 1 1 hidden
encode wide 2560x144 yuv420p 1 -deadline good -cpu-used 8 -tile-columns 3 -error-resilient 1
run wide 0 8 1 1
encode full 640x360 yuv444p 1 -deadline good -cpu-used 5
run full 1 8 0 0
encode deep 640x360 yuv420p10le 1 -deadline good -cpu-used 5
run deep 2 10 1 1

if [ "$status" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
