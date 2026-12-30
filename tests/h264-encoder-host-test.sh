#!/bin/sh
# Encodes made pictures with libmedia's software H.264 encoder (ASan and
# UBSan) and checks that the bytes it gives are those recorded here: a change
# that only moves or speeds up code must leave every access unit and parameter
# set as it was.  A change that is meant to change the output records the new
# hash.  The scenes of pictures that hardly change and the encoder's
# reconstruction are checked against ffmpeg's decoding, and are skipped
# without it.  The streams coded in bands are run twice for each number of
# threads and must be the same bytes.  SANITIZE chooses the sanitizers
# (address,undefined by default, or thread).
# Last line: h264-encoder-host-test: PASS or FAIL.
#   sh tests/h264-encoder-host-test.sh [WORK_DIR]
#   SANITIZE=thread sh tests/h264-encoder-host-test.sh [WORK_DIR]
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
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O2 -g -w -fsanitize="${SANITIZE:-address,undefined}" -fno-sanitize-recover=all \
	-I"$out/include" -I. -I"$media" tests/h264-encoder-host-test.c $sources -lpthread -lm -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
timeout 600 "$out/test" "$out/streams.h264" || { echo "$name: FAIL"; exit 1; }
hash=$(sha256sum "$out/streams.h264" | cut -d' ' -f1)
echo "streams: $(wc -c < "$out/streams.h264") bytes, sha256 $hash"
[ "$hash" = "$expected" ] || { echo "$name: FAIL (the output differs from the recorded one)"; exit 1; }

# The bit rate control alone.
timeout 600 "$out/test" --rate || { echo "$name: FAIL (rate)"; exit 1; }

# A pattern the rates do not hold, stopped: the picture is soon clear again.
timeout 900 "$out/test" --recover 4 || { echo "$name: FAIL (recover)"; exit 1; }

# The threads of the bands: a picture for one band, the caller's threads, opens and closes.
timeout 600 "$out/test" --threads || { echo "$name: FAIL (threads)"; exit 1; }

# The scenes of pictures that hardly change: encoded, decoded by ffmpeg and compared with what was sent.
if command -v ffmpeg >/dev/null 2>&1 && command -v ffprobe >/dev/null 2>&1; then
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

	# The pictures coded in bands, twice for each number of threads: the same bytes, decoded as reconstructed.
	for threads in 2 3 4 9; do
		for run in 1 2; do
			mkdir -p "$out/bands-$threads-$run"
			timeout 600 "$out/test" --bands "$out/bands-$threads-$run" $threads ||
				{ echo "$name: FAIL (bands, $threads threads)"; exit 1; }
		done
		cmp "$out/bands-$threads-1/band.h264" "$out/bands-$threads-2/band.h264" ||
			{ echo "$name: FAIL (bands, $threads threads: two runs differ)"; exit 1; }
		kept="$out/bands-$threads-1/band"
		errors=$(timeout 600 ffmpeg -nostdin -hide_banner -loglevel error -y -f h264 -i "$kept.h264" -f rawvideo \
			-pix_fmt yuv420p "$kept.dec.yuv" 2>&1) || { echo "$errors"; echo "$name: FAIL (ffmpeg $kept)"; exit 1; }
		[ -z "$errors" ] || { echo "$errors"; echo "$name: FAIL (ffmpeg found errors in $kept)"; exit 1; }
		timeout 600 "$out/test" --bands-check "$out/bands-$threads-1" ||
			{ echo "$name: FAIL (bands' pictures, $threads threads)"; exit 1; }
		echo "bands, $threads threads: $(wc -c < "$kept.h264") bytes, sha256 $(sha256sum "$kept.h264" | cut -d' ' -f1)"
	done

	# The pictures under VBR, twice with one thread and with four: the same bytes, the rates kept, and clear once stopped.
	for threads in 1 4; do
		for run in 1 2; do
			mkdir -p "$out/rated-$threads-$run"
			timeout 900 "$out/test" --rated "$out/rated-$threads-$run" $threads >"$out/rated-$threads-$run/log" ||
				{ cat "$out/rated-$threads-$run/log"; echo "$name: FAIL (rated, $threads threads)"; exit 1; }
		done
		cmp "$out/rated-$threads-1/rated.h264" "$out/rated-$threads-2/rated.h264" ||
			{ echo "$name: FAIL (rated, $threads threads: two runs differ)"; exit 1; }
		cat "$out/rated-$threads-1/log"
		kept="$out/rated-$threads-1/rated"
		errors=$(timeout 600 ffmpeg -nostdin -hide_banner -loglevel error -f h264 -i "$kept.h264" -f null - 2>&1) ||
			{ echo "$errors"; echo "$name: FAIL (ffmpeg $kept)"; exit 1; }
		[ -z "$errors" ] || { echo "$errors"; echo "$name: FAIL (ffmpeg found errors in $kept)"; exit 1; }
		# The picture the page stopped at, number 209 from 0: 150 of the scroll and the last of the 60 stopped.
		errors=$(timeout 600 ffmpeg -nostdin -hide_banner -loglevel error -y -f h264 -i "$kept.h264" \
			-vf 'select=eq(n\,209)' -frames:v 1 -f rawvideo -pix_fmt yuv420p "$out/rated-$threads-1/still.dec.yuv" 2>&1) ||
			{ echo "$errors"; echo "$name: FAIL (ffmpeg $kept)"; exit 1; }
		timeout 600 "$out/test" --rated-check "$out/rated-$threads-1" ||
			{ echo "$name: FAIL (rated, $threads threads: the stopped page is not clear)"; exit 1; }
		read_as=
		for entry in level color_range color_space color_transfer color_primaries; do
			value=$(timeout 60 ffprobe -v error -f h264 -select_streams v:0 -show_entries stream=$entry \
				-of default=noprint_wrappers=1:nokey=1 "$kept.h264")
			read_as=${read_as:+$read_as,}$value
		done
		echo "rated, $threads threads: $(wc -c < "$kept.h264") bytes, sha256 $(sha256sum "$kept.h264" | cut -d' ' -f1), $read_as"
		[ "$read_as" = 41,tv,bt709,bt709,bt709 ] || { echo "$name: FAIL (rated: level and colour $read_as)"; exit 1; }
	done

	# The colour description of the streams, as ffprobe reads it: range, matrix, transfer and primaries.
	mkdir -p "$out/colour"
	timeout 600 "$out/test" --colour "$out/colour" || { echo "$name: FAIL (colour)"; exit 1; }
	for signal in none:unknown,unknown,unknown,unknown bt709:tv,bt709,bt709,bt709 \
		170m-full:pc,smpte170m,smpte170m,smpte170m; do
		stream="$out/colour/signal-${signal%%:*}.h264"
		read_as=
		for entry in color_range color_space color_transfer color_primaries; do
			value=$(timeout 60 ffprobe -v error -f h264 -select_streams v:0 -show_entries stream=$entry \
				-of default=noprint_wrappers=1:nokey=1 "$stream")
			read_as=${read_as:+$read_as,}$value
		done
		echo "colour ${signal%%:*}: $read_as"
		[ "$read_as" = "${signal#*:}" ] || { echo "$name: FAIL (colour ${signal%%:*} is not ${signal#*:})"; exit 1; }
	done
else
	echo "$name: skip: the scenes, the reconstruction and the colours need ffmpeg and ffprobe"
fi
echo "$name: PASS"
