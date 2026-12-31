#!/bin/sh
# Builds the screen recorder (userland/desktop/recorder) for the Linux host with
# libmedia's software H.264 encoder and MP4 writer, and tests/keiland-recorder-host-test.c,
# which drives it over a socket as the compositor does, both under ASan and UBSan.
# The recordings are read back with ffprobe and ffmpeg.
#
#   sh tests/keiland-recorder-host-test.sh [WORK_DIR]
#
# The last line is `keiland-recorder-host-test: PASS (N checks, 0 failed)` or
# FAIL; exits 2 if it cannot build.  Needs ffmpeg and ffprobe.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
name=keiland-recorder-host-test
OUT=${1:-$ROOT/build/tmp/$name}
CC=${CC:-cc}

mkdir -p "$OUT/inc/uapi" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2
cp "$ROOT"/include/uapi/*.h "$OUT/inc/uapi/" || exit 2
work=$(mktemp -d "$OUT/run.XXXXXX") || exit 2

cd "$ROOT" || exit 2
R=userland/desktop/recorder
M=userland/desktop/mediafile
L=userland/desktop/libmedia
flags="-std=gnu17 -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -I$OUT/inc -I. -I$L"

# The recorder, with the libmedia it uses; its own sources with every warning.
objects=
for source in $R/main.c $R/video.c $R/output.c $R/rate.c $R/record-wire.c $R/sound.c $R/sound-line.c $R/audio-source.c tests/keiland-recorder-host-stub.c; do
	object="$OUT/$(basename "$source" .c).o"
	"$CC" $flags -Wall -Wextra -Werror -c "$source" -o "$object" || { echo "$name: FAIL (build of $source)"; exit 2; }
	objects="$objects $object"
done
media="$(ls $M/*.c) $L/encoder.c $L/bits.c $L/media-os-posix.c $L/mp3/mp3-header.c $L/flac/flac-header.c
$L/aac/aac-encode.c $L/aac/aac-huffman.c $L/aac/aac-bands.c
$L/video/vcodec-bitreader.c $L/video/vcodec-nal.c $L/video/vcodec-cabac.c
$L/h264/h264sw-enc.c $(ls $L/h264/h264enc-*.c) $L/h264/h264sw-cavlc.c $L/h264/h264sw-mb.c $L/h264/h264sw-tables.c
$L/h265/h265sw-ps.c $L/h265/h265sw-vui.c $L/h265/h265sw-rps.c $L/h265/h265sw-scaling.c"
"$CC" $flags -Wall -Wextra -Werror -Wno-format-truncation $objects $media -o "$OUT/keiland-recorder" -lpthread -ldl -lm ||
	{ echo "$name: FAIL (build of the recorder)"; exit 2; }

# The same recorder, its output.c told that the disk is nearly full.
"$CC" $flags -Wall -Wextra -Werror -include tests/keiland-recorder-host-full.h -c $R/output.c -o "$OUT/output-full.o" ||
	{ echo "$name: FAIL (build of output.c with a full disk)"; exit 2; }
full=
for object in $objects; do
	if [ "$object" = "$OUT/output.o" ]; then
		object="$OUT/output-full.o"
	fi
	full="$full $object"
done
"$CC" $flags -Wall -Wextra -Werror -Wno-format-truncation $full $media -o "$OUT/keiland-recorder-full" -lpthread -ldl -lm ||
	{ echo "$name: FAIL (build of the recorder with a full disk)"; exit 2; }

# The test, which speaks the wire protocol as the compositor.
"$CC" $flags -Wall -Wextra -Werror tests/$name.c $R/record-wire.c $R/rate.c -o "$OUT/$name" ||
	{ echo "$name: FAIL (build of the test)"; exit 2; }

timeout 900 "$OUT/$name" "$OUT/keiland-recorder" "$work" "$OUT/keiland-recorder-full"
