#!/bin/sh
# Builds and runs tests/flac-decode-host-test.c: libmedia's FLAC decoder, bit
# for bit against the STREAMINFO MD5 of ffmpeg's files (compression levels,
# 16 and 24 bits, 1 to 8 channels, up to 192 kHz), against streams the test
# codes itself (every kind of subframe, rice method and channel coding, forbidden
# values), through the back end, and on changed and cut frames, under ASan and
# UBSan; then a 60-second decode timed with -O2.
#
#   sh tests/flac-decode-host-test.sh [OUTDIR [FUZZCOUNT]]
#
# The last line is `flac-decode-host-test: PASS` or FAIL; exits 2 if it cannot
# build or make the files.  Needs ffmpeg, md5sum and the Vulkan loader of the
# host.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/flac-decode-host-test}
FUZZ=${2:-50000}
CC=${CC:-cc}
name=flac-decode-host-test

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" "$OUT/inc/uapi" "$OUT/inc/vulkan" "$OUT/obj" "$OUT/fast" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2
cp "$ROOT"/include/uapi/*.h "$OUT/inc/uapi/" || exit 2
cp "$ROOT/include/libc/vulkan/vulkan_zedbsd.h" "$OUT/inc/vulkan/" || exit 2
cp /usr/include/vulkan/vulkan_core.h /usr/include/vulkan/vk_platform.h "$OUT/inc/vulkan/" || exit 2
work=$(mktemp -d "$OUT/run.XXXXXX") || exit 2
list="$work/list"
: > "$list"

# encode NAME RATE CHANNELS SECONDS FORMAT OPTIONS...: a tone and noise, and ffmpeg's decoded bytes of it.
encode() {
	file=$1
	rate=$2
	channels=$3
	seconds=$4
	format=$5
	shift 5
	raw=s16le
	[ "$format" = s32 ] && raw=s24le
	ffmpeg -v quiet -y -f lavfi -i "sine=frequency=440:sample_rate=$rate:duration=$seconds" \
	    -f lavfi -i "anoisesrc=sample_rate=$rate:duration=$seconds:amplitude=0.3:seed=7" \
	    -filter_complex "[0][1]amix=inputs=2,aformat=sample_fmts=$format" -ac "$channels" \
	    -c:a flac -ar "$rate" -sample_fmt "$format" "$@" "$work/$file" || exit 2
	ffmpeg -v quiet -y -i "$work/$file" -f "$raw" "$work/$file.raw" || exit 2
	echo "$file" >> "$list"
}

# Every level asked, both sample sizes, the channel counts and rates.
for level in 0 5 8 12; do
	for format in s16 s32; do
		for channels in 1 2 6 8; do
			for rate in 44100 96000 192000; do
				encode "l$level-$format-c$channels-$rate.flac" "$rate" "$channels" 0.2 "$format" -compression_level "$level"
			done
		done
	done
done
encode stereo48.flac 48000 2 2 s16
encode minute.flac 44100 2 60 s16

cd "$ROOT" || exit 2
U=userland/desktop
list_of() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$ROOT/$1" | grep -o 'userland/[^ \\]*\.c'
}

# The FLAC sources are compiled with every warning an error, the others as they are.
strict="tests/$name.c $(ls $U/libmedia/flac/*.c) $U/mediafile/flac.c $U/libmedia/audio/downmix.c $U/libmedia/pcm/pcm.c"
others=
for file in $(list_of $U/libmedia/sources.mk LIBMEDIA_SOURCES) $U/libmedia/media-os-posix.c; do
	case " $(echo $strict) " in
	*" $file "*) ;;
	*) others="$others $file" ;;
	esac
done

# build DIR FLAGS: the objects and the program in DIR.
build() {
	dir=$1
	flags="-std=gnu17 -D_GNU_SOURCE $2 -I$OUT/inc -I. -I$U/libmedia"
	for group in strict others; do
		warnings="-Wall -Wextra -Werror"
		files=$strict
		if [ "$group" = others ]; then
			warnings=-w
			files=$others
		fi
		for file in $files; do
			printf '%s\n' "$file"
		done | xargs -P 3 -I @SRC@ sh -c '"$1" $2 $3 -c "$5" -o "$4/$(printf %s "$5" | tr / -).o"' \
		    compile "$CC" "$flags" "$warnings" "$dir" @SRC@ || return 1
	done
	objects=
	for file in $strict $others; do
		objects="$objects $dir/$(printf %s "$file" | tr / -).o"
	done
	"$CC" $3 $objects -lvulkan -lpthread -ldl -lm -o "$dir/$name"
}
build "$OUT/obj" "-g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all" "-fsanitize=address,undefined" ||
	{ echo "$name: FAIL (build)"; exit 2; }
build "$OUT/fast" "-O2" "" || { echo "$name: FAIL (build -O2)"; exit 2; }

status=0
timeout 900 "$OUT/obj/$name" files "$work" || status=1
timeout 60 "$OUT/obj/$name" built "$work" || status=1
timeout 900 "$OUT/obj/$name" fuzz "$work" "$FUZZ" || status=1
timeout 60 "$OUT/fast/$name" time "$work" || status=1
if [ "$status" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
