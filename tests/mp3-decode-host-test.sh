#!/bin/sh
# Builds and runs tests/mp3-decode-host-test.c: libmedia's MP3 decoder against
# ffmpeg's samples (nine rates, one and two channels, constant and variable bit
# rates, short blocks), the gapless length, seeks, cut and damaged streams,
# broken files, and the engine's feed of MP3 packets, under ASan and UBSan.
#
#   sh tests/mp3-decode-host-test.sh [OUTDIR [FUZZCOUNT]]
#
# The last line is `mp3-decode-host-test: PASS` or FAIL; exits 2 if it cannot
# build or make the files.  Needs ffmpeg and the Vulkan loader of the host.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/mp3-decode-host-test}
FUZZ=${2:-5000}
CC=${CC:-cc}
name=mp3-decode-host-test

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" "$OUT/inc/uapi" "$OUT/inc/vulkan" "$OUT/obj" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2
cp "$ROOT"/include/uapi/*.h "$OUT/inc/uapi/" || exit 2
cp "$ROOT/include/libc/vulkan/vulkan_zedbsd.h" "$OUT/inc/vulkan/" || exit 2
cp /usr/include/vulkan/vulkan_core.h /usr/include/vulkan/vk_platform.h "$OUT/inc/vulkan/" || exit 2
work=$(mktemp -d "$OUT/run.XXXXXX") || exit 2

# encode NAME RATE CHANNELS SECONDS SIGNAL ffmpeg-options...
encode() {
	encode_name=$1
	encode_rate=$2
	encode_channels=$3
	encode_seconds=$4
	encode_signal=$5
	shift 5
	encode_layout=stereo
	[ "$encode_channels" -eq 1 ] && encode_layout=mono
	ffmpeg -v error -y -f lavfi -i "aevalsrc='$encode_signal':s=$encode_rate:d=$encode_seconds:c=$encode_layout" \
	    "$@" "$work/$encode_name" || exit 2
}

# The sound: tones and a sweep on the left, a tone with short bursts of noise on the right.
left='0.4*sin(2*PI*440*t)+0.2*sin(2*PI*(200+900*t)*t)'
right='0.4*sin(2*PI*660*t)+lt(mod(t,0.25),0.01)*(random(0)*1.2-0.6)'
# Sharp changes, which the encoder codes as short blocks.
bursts='gt(mod(t,0.11),0.104)*(random(1)*1.6-0.8)+0.05*sin(2*PI*330*t)'
stereo="$left|$right"
sharp="$bursts|$bursts"

names=
for rate in 8000 11025 12000 16000 22050 24000 32000 44100 48000; do
	for channels in 1 2; do
		tones=$left
		short=$bursts
		[ "$channels" -eq 2 ] && tones=$stereo && short=$sharp
		modes="cbr vbr short"
		[ "$rate" -ge 32000 ] && modes="cbr vbr short high"
		for mode in $modes; do
			base="$rate-$channels-1-$mode"
			case $mode in
			cbr) encode "$base.mp3" $rate $channels 1 "$tones" -c:a libmp3lame -b:a 128k ;;
			vbr) encode "$base.mp3" $rate $channels 1 "$tones" -c:a libmp3lame -q:a 4 ;;
			high) encode "$base.mp3" $rate $channels 1 "$tones" -c:a libmp3lame -b:a 320k ;;
			short) encode "$base.mp3" $rate $channels 1 "$short" -c:a libmp3lame -q:a 2 ;;
			esac
			# ffmpeg's samples of every frame, and with the encoder's delay and padding cut.
			ffmpeg -v error -y -flags2 skip_manual -i "$work/$base.mp3" -c:a pcm_f32le -f f32le "$work/$base.raw.f32" || exit 2
			ffmpeg -v error -y -i "$work/$base.mp3" -c:a pcm_f32le -f f32le "$work/$base.gapless.f32" || exit 2
			names="$names $base"
		done
	done
done
# Frames of very little main data, which keep theirs far back: the reader's preroll covers them.
for low in 24000-1-3-low 22050-1-3-vbr 24000-1-3-vbr; do
	rate=${low%%-*}
	case $low in
	*-low) encode "$low.mp3" $rate 1 3 "$left" -c:a libmp3lame -b:a 8k ;;
	*) encode "$low.mp3" $rate 1 3 "$left" -c:a libmp3lame -q:a 4 ;;
	esac
	ffmpeg -v error -y -flags2 skip_manual -i "$work/$low.mp3" -c:a pcm_f32le -f f32le "$work/$low.raw.f32" || exit 2
	ffmpeg -v error -y -i "$work/$low.mp3" -c:a pcm_f32le -f f32le "$work/$low.gapless.f32" || exit 2
	names="$names $low"
done
encode layer2.mp2 44100 2 1 "$stereo" -c:a mp2 -b:a 128k
encode change-44100-2.mp3 44100 2 1 "$stereo" -c:a libmp3lame -b:a 128k
encode change-44100-1.mp3 44100 1 1 "$left" -c:a libmp3lame -b:a 96k
encode change-48000-2.mp3 48000 2 1 "$stereo" -c:a libmp3lame -b:a 128k
encode fuzz-44100.mp3 44100 2 0.4 "$sharp" -c:a libmp3lame -q:a 3
encode fuzz-22050.mp3 22050 2 0.4 "$stereo" -c:a libmp3lame -b:a 64k
encode fuzz-8000.mp3 8000 1 0.5 "$bursts" -c:a libmp3lame -b:a 24k
encode fuzz-mono.mp3 48000 1 0.4 "$left" -c:a libmp3lame -q:a 6
encode engine.mp3 44100 2 3 "$stereo" -c:a libmp3lame -b:a 128k

cd "$ROOT" || exit 2
U=userland/desktop
list() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$ROOT/$1" | grep -o 'userland/[^ \\]*\.c'
}

# The MP3 sources are compiled with every warning an error, the others as they are.
strict="tests/mp3-decode-host-test.c $(ls $U/libmedia/mp3/*.c) $U/mediafile/mp3.c $U/libmedia/audio/sound.c"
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

status=0
set -- $names
third=$((($# + 2) / 3))
part=0
while [ $# -gt 0 ]; do
	group=
	count=0
	while [ $# -gt 0 ] && [ "$count" -lt "$third" ]; do
		group="$group $1"
		shift
		count=$((count + 1))
	done
	part=$((part + 1))
	timeout 600 "$OUT/$name" decode "$work" $group >"$work/decode-$part.log" 2>&1 &
	eval "pid_$part=$!"
done
part=1
while [ "$part" -le 3 ]; do
	eval "pid=\${pid_$part:-}"
	if [ -n "$pid" ]; then
		wait "$pid" || status=1
		cat "$work/decode-$part.log"
	fi
	part=$((part + 1))
done
timeout 60 "$OUT/$name" refuse "$work" || status=1
timeout 60 "$OUT/$name" change "$work" || status=1
timeout 900 "$OUT/$name" fuzz "$work" "$FUZZ" || status=1
timeout 60 "$OUT/$name" engine "$work" || status=1
if [ "$status" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
