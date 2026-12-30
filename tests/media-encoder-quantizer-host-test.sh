#!/bin/sh
# Checks, on the Linux host, media_encoder_set_quantizer with libmedia's software
# H.264 encoder, and reads the quantizer of each slice of the stream it writes
# with ffmpeg.  Builds tests/media-encoder-quantizer-host-test.c with the
# encoder's sources.
# Last line: media-encoder-quantizer-host-test: PASS or FAIL.
#   sh tests/media-encoder-quantizer-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=media-encoder-quantizer-host-test
work=${1:-$root/build/tmp/media-encoder-quantizer}
CC=${CC:-cc}
L=userland/desktop/libmedia
mkdir -p "$work/inc/uapi" || exit 1
cp include/uapi/*.h "$work/inc/uapi/" || exit 1

# The encoder may be split over more h264enc-*.c files.
extra=
for file in "$L"/h264/h264enc-*.c; do
	[ -f "$file" ] && extra="$extra $file"
done

"$CC" -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -I"$work/inc" -I"$root" \
	-c tests/$name.c -o "$work/$name.o" ||
	{ echo "$name: FAIL (build of the test)"; exit 1; }
"$CC" -std=gnu17 -D_GNU_SOURCE -O1 -g -w -I"$work/inc" -I"$root" -I"$L" "$work/$name.o" \
	"$L/encoder.c" "$L/bits.c" "$L/media-os-posix.c" "$L/h264/h264sw-enc.c" $extra \
	"$L/h264/h264sw-cavlc.c" "$L/h264/h264sw-mb.c" "$L/h264/h264sw-tables.c" \
	"$L/h265/h265sw-ps.c" "$L/h265/h265sw-vui.c" "$L/h265/h265sw-rps.c" "$L/h265/h265sw-scaling.c" \
	"$L/video/vcodec-bitreader.c" "$L/video/vcodec-nal.c" "$L/video/vcodec-cabac.c" \
	-lpthread -lm -o "$work/$name" ||
	{ echo "$name: FAIL (build)"; exit 1; }

timeout 120 "$work/$name" "$work/out.h264" || { echo "$name: FAIL"; exit 1; }

# The pictures' parameter set starts at quantizer 26 (pic_init_qp_minus26 is 0),
# so a slice's quantizer is 26 + slice_qp_delta: the first five pictures were
# sent at 20 and the other seven at 40.
timeout 120 ffmpeg -hide_banner -nostdin -f h264 -i "$work/out.h264" -c copy -bsf:v trace_headers -f null - \
	>"$work/trace.log" 2>&1 || { echo "$name: FAIL (ffmpeg, see $work/trace.log)"; exit 1; }
init=$(awk '/pic_init_qp_minus26/ { print $NF }' "$work/trace.log" | sort -u)
slices=$(awk '/slice_qp_delta/ { printf "%d ", 26 + $NF }' "$work/trace.log")
echo "slice quantizers: $slices"
[ "$init" = 0 ] || { echo "$name: FAIL (pic_init_qp_minus26 is $init)"; exit 1; }
[ "$slices" = "20 20 20 20 20 40 40 40 40 40 40 40 " ] || { echo "$name: FAIL (slice quantizers)"; exit 1; }
echo "$name: PASS"
