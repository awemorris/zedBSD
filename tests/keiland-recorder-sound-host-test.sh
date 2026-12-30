#!/bin/sh
# The screen recorder's sound on the host: audiod built for the host
# (-DAUDIOD_HOST_TEST, its socket and the seat's and Bluetooth daemon's uids
# from the environment), the recorder built to reach that socket, and
# tests/keiland-recorder-sound-host-test.c, which plays tones through audiod
# while it drives the recorder as the compositor does.  The recordings are
# read back with ffprobe and ffmpeg.  The test starts and kills only the
# audiod it started.
#
#   sh tests/keiland-recorder-sound-host-test.sh
#
# The last line is `keiland-recorder-sound-host-test: PASS (N checks, 0 failed)`
# or FAIL; exits 2 if it cannot build.  Needs ffmpeg and ffprobe.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
name=keiland-recorder-sound-host-test
CC=${CC:-cc}

mkdir -p "$ROOT/build/tmp/rec-sound/inc/uapi" || exit 2
OUT=$ROOT/build/tmp/rec-sound
cp "$ROOT"/include/uapi/*.h "$OUT/inc/uapi/" || exit 2
work=$(mktemp -d "$OUT/XXXXXX") || exit 2
socket=$work/a.sock

cd "$ROOT" || exit 2
R=userland/desktop/recorder
M=userland/desktop/mediafile
L=userland/desktop/libmedia
A=userland/base/audiod
flags="-std=gnu17 -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -I$OUT/inc -I. -I$L"

# audiod for the host, as its own tests build it.
"$CC" -std=gnu11 -D_GNU_SOURCE -DAUDIOD_HOST_TEST -Wall -Wextra -Werror -Wno-clobbered -O1 -g -I. -Iinclude \
	$A/main.c $A/mix.c $A/device.c $A/route.c $A/asrc.c -lm -o "$work/audiod" ||
	{ echo "$name: FAIL (build of audiod)"; exit 2; }

# The recorder, with the libmedia it uses; its own sources with every warning.
socket_flag="-DAUDIO_SOURCE_SOCKET_PATH=\"$socket\""
objects=
for source in $R/main.c $R/video.c $R/output.c $R/rate.c $R/record-wire.c $R/sound.c $R/sound-line.c $R/audio-source.c tests/keiland-recorder-host-stub.c; do
	object="$work/$(basename "$source" .c).o"
	"$CC" $flags "$socket_flag" -Wall -Wextra -Werror -c "$source" -o "$object" || { echo "$name: FAIL (build of $source)"; exit 2; }
	objects="$objects $object"
done
media="$(ls $M/*.c) $L/encoder.c $L/bits.c $L/media-os-posix.c $L/mp3/mp3-header.c $L/flac/flac-header.c
$L/aac/aac-encode.c $L/aac/aac-huffman.c $L/aac/aac-bands.c
$L/video/vcodec-bitreader.c $L/video/vcodec-nal.c $L/video/vcodec-cabac.c
$L/h264/h264sw-enc.c $(ls $L/h264/h264enc-*.c) $L/h264/h264sw-cavlc.c $L/h264/h264sw-mb.c $L/h264/h264sw-tables.c
$L/h265/h265sw-ps.c $L/h265/h265sw-vui.c $L/h265/h265sw-rps.c $L/h265/h265sw-scaling.c"
"$CC" $flags -Wall -Wextra -Werror -Wno-format-truncation $objects $media -o "$work/keiland-recorder" -lpthread -ldl -lm ||
	{ echo "$name: FAIL (build of the recorder)"; exit 2; }

# The test, the compositor and the speaker.
"$CC" $flags "$socket_flag" "-DTEST_SOCKET=\"$socket\"" -Wall -Wextra -Werror tests/$name.c $R/audio-source.c $R/record-wire.c -lm -o "$work/test" ||
	{ echo "$name: FAIL (build of the test)"; exit 2; }

timeout 600 "$work/test" "$work/audiod" "$work/keiland-recorder" "$work"
status=$?
if grep -E 'ERROR: AddressSanitizer|runtime error' "$work/audiod.log"; then
	status=1
fi
exit "$status"
