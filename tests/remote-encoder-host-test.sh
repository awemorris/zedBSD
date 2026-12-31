#!/bin/sh
# Checks, on the Linux host, the compositor's encoder of a remote display
# (userland/desktop/wayland/remote-encoder.c) over libmedia's encoder boundary
# and software H.264 encoder, with a stand-in for the hardware back end that
# fails where the test says.  Builds tests/remote-encoder-host-test.c, then
# reads the stream written across a change of encoder with ffmpeg and ffprobe.
# Last line: remote-encoder-host-test: PASS or FAIL.
#   sh tests/remote-encoder-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=remote-encoder-host-test
work=${1:-$root/build/tmp/remote-encoder}
CC=${CC:-cc}
L=userland/desktop/libmedia
W=userland/desktop/wayland
mkdir -p "$work/inc/uapi" || exit 1
cp include/uapi/*.h "$work/inc/uapi/" || exit 1

# The encoder may be split over more h264enc-*.c files.
extra=
for file in "$L"/h264/h264enc-*.c; do
	[ -f "$file" ] && extra="$extra $file"
done

# The test and the code under test are built with every warning an error; the
# test takes the system log's calls, so the C library must not rename them.
"$CC" -std=gnu17 -D_GNU_SOURCE -U_FORTIFY_SOURCE -O1 -g -Wall -Wextra -Werror -I"$work/inc" -I"$root" \
	-c tests/$name.c -o "$work/$name.o" ||
	{ echo "$name: FAIL (build of the test)"; exit 1; }
"$CC" -std=gnu17 -D_GNU_SOURCE -U_FORTIFY_SOURCE -O1 -g -Wall -Wextra -Werror -I"$work/inc" -I"$root" \
	-c "$W/remote-encoder.c" -o "$work/remote-encoder.o" ||
	{ echo "$name: FAIL (build of remote-encoder.c)"; exit 1; }
"$CC" -std=gnu17 -D_GNU_SOURCE -O1 -g -w -I"$work/inc" -I"$root" -I"$L" "$work/$name.o" "$work/remote-encoder.o" \
	"$L/encoder.c" "$L/bits.c" "$L/media-os-posix.c" "$L/h264/h264sw-enc.c" $extra \
	"$L/h264/h264sw-cavlc.c" "$L/h264/h264sw-mb.c" "$L/h264/h264sw-tables.c" \
	"$L/h265/h265sw-ps.c" "$L/h265/h265sw-vui.c" "$L/h265/h265sw-rps.c" "$L/h265/h265sw-scaling.c" \
	"$L/video/vcodec-bitreader.c" "$L/video/vcodec-nal.c" "$L/video/vcodec-cabac.c" \
	-lpthread -lm -o "$work/$name" ||
	{ echo "$name: FAIL (build)"; exit 1; }

timeout 120 "$work/$name" "$work/out.h264" || { echo "$name: FAIL"; exit 1; }

# The stream of ten pictures, the last eight of them from the software encoder
# that took over, decodes without a word and gives ten frames.
noise=$(timeout 120 ffmpeg -v error -nostdin -f h264 -i "$work/out.h264" -f null - 2>&1) ||
	{ echo "$noise"; echo "$name: FAIL (ffmpeg)"; exit 1; }
[ -z "$noise" ] || { echo "$noise"; echo "$name: FAIL (ffmpeg's messages)"; exit 1; }
frames=$(timeout 120 ffprobe -v error -f h264 -count_frames -select_streams v:0 \
	-show_entries stream=nb_read_frames -of csv=p=0 "$work/out.h264")
echo "frames decoded: $frames"
[ "$frames" = 10 ] || { echo "$name: FAIL (frames)"; exit 1; }
echo "$name: PASS"
