#!/bin/sh
# Encodes made pictures with libmedia's software H.264 encoder (ASan and
# UBSan) and checks that the bytes it gives are those recorded here: a change
# that only moves or speeds up code must leave every access unit and parameter
# set as it was.  A change that is meant to change the output records the new
# hash.  The scenes of pictures that hardly change and the encoder's
# reconstruction are checked against ffmpeg's decoding, and are skipped
# without it.
# Last line: h264-encoder-host-test: PASS or FAIL.
#   sh tests/h264-encoder-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-${TMPDIR:-build/tmp}/h264-encoder}
name=h264-encoder-host-test
expected=c833202a3e40e6f5c23953557e5353049bd336444db6debd1b6091833c55cf5f
mkdir -p "$out/include/uapi"
cp include/uapi/*.h "$out/include/uapi/" || { echo "$name: FAIL (headers)"; exit 1; }

media=userland/desktop/libmedia
sources="$media/encoder.c $media/bits.c $media/media-os-posix.c $media/h264/h264sw-enc.c"
sources="$sources $media/h264/h264sw-cavlc.c $media/h264/h264sw-mb.c $media/h264/h264sw-tables.c"
sources="$sources $media/h265/h265sw-ps.c $media/h265/h265sw-vui.c $media/h265/h265sw-rps.c $media/h265/h265sw-scaling.c"
sources="$sources $media/video/vcodec-bitreader.c $media/video/vcodec-nal.c $media/video/vcodec-cabac.c"
for file in "$media"/h264/h264enc-*.c; do
	[ -f "$file" ] && sources="$sources $file"
done

# shellcheck disable=SC2086
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O2 -g -w -fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$out/include" -I. -I"$media" tests/h264-encoder-host-test.c $sources -lpthread -lm -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
timeout 600 "$out/test" "$out/streams.h264" || { echo "$name: FAIL"; exit 1; }
hash=$(sha256sum "$out/streams.h264" | cut -d' ' -f1)
echo "streams: $(wc -c < "$out/streams.h264") bytes, sha256 $hash"
[ "$hash" = "$expected" ] || { echo "$name: FAIL (the output differs from the recorded one)"; exit 1; }

# The scenes of pictures that hardly change: encoded, decoded by ffmpeg and compared with what was sent.
if command -v ffmpeg >/dev/null 2>&1; then
	mkdir -p "$out/scenes"
	timeout 600 "$out/test" --scenes "$out/scenes" || { echo "$name: FAIL (scenes)"; exit 1; }
	for stream in "$out"/scenes/*.h264; do
		scene=${stream%.h264}
		errors=$(timeout 600 ffmpeg -nostdin -hide_banner -loglevel error -y -f h264 -i "$stream" -f rawvideo \
			-pix_fmt yuv420p "$scene.dec.yuv" 2>&1) || { echo "$errors"; echo "$name: FAIL (ffmpeg $scene)"; exit 1; }
		[ -z "$errors" ] || { echo "$errors"; echo "$name: FAIL (ffmpeg found errors in $scene)"; exit 1; }
	done
	timeout 600 "$out/test" --check "$out/scenes" || { echo "$name: FAIL (scenes' pictures)"; exit 1; }

	# The encoder's reconstruction is what ffmpeg decodes, byte for byte.
	mkdir -p "$out/recon"
	timeout 600 "$out/test" --recon "$out/recon" || { echo "$name: FAIL (recon)"; exit 1; }
	for stream in "$out"/recon/*.h264; do
		kept=${stream%.h264}
		errors=$(timeout 600 ffmpeg -nostdin -hide_banner -loglevel error -y -f h264 -i "$stream" -f rawvideo \
			-pix_fmt yuv420p "$kept.dec.yuv" 2>&1) || { echo "$errors"; echo "$name: FAIL (ffmpeg $kept)"; exit 1; }
		[ -z "$errors" ] || { echo "$errors"; echo "$name: FAIL (ffmpeg found errors in $kept)"; exit 1; }
		cmp "$kept.yuv" "$kept.dec.yuv" || { echo "$name: FAIL (the reconstruction of $kept is not what decodes)"; exit 1; }
	done
	echo "reconstruction: the same as ffmpeg's decoding"
else
	echo "$name: skip: the scenes and the reconstruction need ffmpeg"
fi
echo "$name: PASS"
