#!/bin/sh
# Builds and runs tests/opus-player-host-test.c: libmedia playing Opus files that
# ffmpeg's libopus makes (tones in Ogg, WebM and MP4; a voice-like sound with
# and without its error correction; 3 to 8 channels mixed to two), through the
# reader and the decoder, under ASan and UBSan.
#
#   sh tests/opus-player-host-test.sh [OUTDIR]
#
# The last line is `opus-player-host-test: PASS` or FAIL; exits 2 if it cannot
# build or make the files.  Needs ffmpeg with libopus and the Vulkan loader of
# the host.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/opus-player-host-test}
CC=${CC:-cc}
name=opus-player-host-test

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" "$OUT/inc/uapi" "$OUT/inc/vulkan" "$OUT/obj" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2
cp "$ROOT"/include/uapi/*.h "$OUT/inc/uapi/" || exit 2
cp "$ROOT/include/libc/vulkan/vulkan_zedbsd.h" "$OUT/inc/vulkan/" || exit 2
cp /usr/include/vulkan/vulkan_core.h /usr/include/vulkan/vk_platform.h "$OUT/inc/vulkan/" || exit 2
work=$(mktemp -d "$OUT/run.XXXXXX") || exit 2

cd "$ROOT" || exit 2
U=userland/desktop
list() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$ROOT/$1" | grep -o 'userland/[^ \\]*\.c'
}

# The Opus sources are compiled with every warning an error, the others as they are.
strict="tests/opus-player-host-test.c $(ls $U/libmedia/opus/*.c) $U/libmedia/audio/sound.c"
others=
for file in $(list $U/libmedia/sources.mk LIBMEDIA_SOURCES) $U/libmedia/media-os-posix.c; do
	case " $(echo $strict) " in
	*" $file "*) ;;
	*) others="$others $file" ;;
	esac
done

flags="-std=gnu17 -D_GNU_SOURCE -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all
    -I$OUT/inc -I. -I$U/libmedia"
compile() {
	compile_warnings=$1
	shift
	for file in $@; do
		printf '%s\n' "$file"
	done | xargs -P 3 -I @SRC@ sh -c '"$1" $2 $3 -c "$5" -o "$4/$(printf %s "$5" | tr / -).o"' \
	    compile "$CC" "$(echo $flags)" "$compile_warnings" "$OUT/obj" @SRC@
}
compile "-Wall -Wextra -Werror" $strict || { echo "$name: FAIL (build)"; exit 2; }
compile -w $others || { echo "$name: FAIL (build)"; exit 2; }
objects=
for file in $strict $others; do
	objects="$objects $OUT/obj/$(printf %s "$file" | tr / -).o"
done
"$CC" -fsanitize=address,undefined $objects -lvulkan -lpthread -ldl -lm -o "$OUT/$name" ||
	{ echo "$name: FAIL (build)"; exit 2; }

timeout 60 "$OUT/$name" voice "$work" || exit 2

# encode NAME CHANNELS APPLICATION BITRATE: 2 s of 1 kHz on the left and 3 kHz on the right from 0.1 s.
files=
encode() {
	encode_layout=stereo
	encode_signal='0.5*sin(2*PI*1000*t)*gte(t,0.1)|0.5*sin(2*PI*3000*t)*gte(t,0.1)'
	if [ "$2" -eq 1 ]; then
		encode_layout=mono
		encode_signal='0.5*sin(2*PI*1000*t)*gte(t,0.1)'
	fi
	for container in ogg webm mp4; do
		file="$2-$4-$3.$container"
		ffmpeg -v error -y -f lavfi -i "aevalsrc='$encode_signal':s=48000:d=2:c=$encode_layout" \
		    -c:a libopus -application "$3" -b:a "$4k" "$work/$file" || exit 2
		files="$files $file"
	done
}
for application in voip audio; do
	for rate in 32 96 256; do
		encode x 2 $application $rate
	done
	for rate in 12 32 96; do
		encode x 1 $application $rate
	done
done

# A rising tone on each side, which never repeats, for the seek.
for container in ogg webm mp4; do
	ffmpeg -v error -y -f lavfi -i "aevalsrc='0.4*sin(2*PI*(300*t+400*t*t))|0.4*sin(2*PI*(500*t+700*t*t))':s=48000:d=2:c=stereo" \
	    -c:a libopus -b:a 96k "$work/sweep.$container" || exit 2
done

# Surround sound: channel i is a tone of 400 + 300 i Hz.  surround-C.webm keeps the channels in their order, one
# mono stream each (mapping family 255); coupled-6 is 5.1 with its two stereo streams (mapping family 1).
tones() {
	tones_signal=
	tones_channel=0
	while [ "$tones_channel" -lt "$1" ]; do
		tones_signal="${tones_signal:+$tones_signal|}0.5*sin(2*PI*$((400 + 300 * tones_channel))*t)"
		tones_channel=$((tones_channel + 1))
	done
	printf %s "$tones_signal"
}
for pair in 3:3.0 4:quad 5:5.0 6:5.1 7:6.1 8:7.1; do
	count=${pair%%:*}
	ffmpeg -v error -y -f lavfi -i "aevalsrc='$(tones "$count")':s=48000:d=2:c=${pair#*:}" \
	    -c:a libopus -mapping_family 255 -b:a $((64 * count))k "$work/surround-$count.webm" || exit 2
done
for container in ogg webm mp4; do
	ffmpeg -v error -y -f lavfi -i "aevalsrc='$(tones 6)':s=48000:d=2:c=5.1" \
	    -c:a libopus -mapping_family 1 -b:a 384k "$work/coupled-6.$container" || exit 2
done

# The voice-like sound, with and without error correction.
for channels in 1 2; do
	rate=20k
	[ "$channels" -eq 2 ] && rate=32k
	for duration in 40 60; do
		for fec in 0 1; do
			ffmpeg -v error -y -f f32le -ar 48000 -ac $channels -i "$work/voice-$channels.f32" \
			    -c:a libopus -application voip -fec $fec -packet_loss 20 -frame_duration $duration \
			    -b:a $rate -cutoff 8000 "$work/voice-$channels-$duration-fec$fec.ogg" || exit 2
		done
	done
done

status=0
timeout 600 "$OUT/$name" play "$work" $files || status=1
timeout 900 "$OUT/$name" extra "$work" || status=1
timeout 900 "$OUT/$name" surround "$work" || status=1
if [ "$status" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
