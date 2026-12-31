#!/bin/sh
# Builds and runs tests/browser-mse-webm-host-test.c: a SourceBuffer's store
# (libbrowser's page/mse.c) reading WebM of VP9 pictures and Opus sound, under
# ASan and UBSan,
# on bytes the test builds and on files that ffmpeg makes.
#
#   sh tests/browser-mse-webm-host-test.sh [OUTDIR]
#
# The last line is `browser-mse-webm-host-test: PASS (N checks)` or FAIL;
# exits 2 if it cannot build.  Needs ffmpeg and ffprobe (libvpx-vp9, libopus, libx264, AAC) and the
# Vulkan loader of the host.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/browser-mse-webm-host-test}
CC=${CC:-cc}
name=browser-mse-webm-host-test

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" "$OUT/inc/uapi" "$OUT/inc/vulkan" "$OUT/obj" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2
cp "$ROOT"/include/uapi/*.h "$OUT/inc/uapi/" || exit 2
cp "$ROOT/include/libc/vulkan/vulkan_zedbsd.h" "$OUT/inc/vulkan/" || exit 2
# vulkan_zedbsd.h reads vulkan_core.h beside it: the host's, as the Linux build does.
cp /usr/include/vulkan/vulkan_core.h /usr/include/vulkan/vk_platform.h "$OUT/inc/vulkan/" || exit 2
work=$(mktemp -d "$OUT/run.XXXXXX") || exit 2

# made NAME OPTIONS...: a file the test reads.
made() {
	file=$1
	shift
	ffmpeg -v error -y "$@" "$work/$file" || exit 2
}

made opus.webm -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=3" -ac 2 -c:a libopus -f webm
made aac.mp4 -f lavfi -i "sine=frequency=330:sample_rate=48000:duration=1" -ac 2 -c:a aac \
    -movflags frag_keyframe+empty_moov+default_base_moof -f mp4
made av.mp4 -f lavfi -i "testsrc2=size=64x64:rate=25:duration=1" \
    -f lavfi -i "sine=frequency=550:sample_rate=48000:duration=1" -ac 2 -c:v libx264 -c:a aac \
    -movflags frag_keyframe+empty_moov+default_base_moof -f mp4

# VP9 pictures with Opus sound, as ffmpeg's WebM muxer writes them, and the
# number of pictures each holds.
made_video() {
	video=$1
	shift
	made "$video" -f lavfi -i "testsrc2=size=160x90:rate=30:duration=2" \
	    -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=2" -ac 2 -c:v libvpx-vp9 -deadline realtime -cpu-used 8 \
	    -g 20 -b:v 200k -c:a libopus "$@" -f webm
	ffprobe -v error -count_packets -select_streams v -show_entries stream=nb_read_packets -of csv=p=0 "$work/$video" >"$work/$video.count" || exit 2
}
made_video vp9.webm
# A DASH file holds one track.
made vp9-dash.webm -f lavfi -i "testsrc2=size=160x90:rate=30:duration=2" -c:v libvpx-vp9 -deadline realtime -cpu-used 8 \
    -g 20 -b:v 200k -dash 1 -f webm
ffprobe -v error -count_packets -select_streams v -show_entries stream=nb_read_packets -of csv=p=0 "$work/vp9-dash.webm" \
    >"$work/vp9-dash.webm.count" || exit 2
made_video vp9-limit.webm -cluster_time_limit 200

cd "$ROOT" || exit 2
U=userland/desktop
list() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$ROOT/$1" | grep -o 'userland/[^ \\]*\.c'
}

# The sources the changes are in are compiled with every warning an error, the others as they are.
strict="tests/browser-mse-webm-host-test.c tests/webm-build.c $U/libbrowser/page/mse.c $U/libbrowser/base/media-type.c"
others="$U/libbrowser/base/ranges.c $U/libbrowser/base/thread.c userland/tests/browser-threads/threads-posix.c $U/libmedia/media-os-posix.c"
for file in $(list $U/libmedia/sources.mk LIBMEDIA_SOURCES); do
	case " $others " in
	*" $file "*) ;;
	*) others="$others $file" ;;
	esac
done

flags="-std=gnu17 -D_GNU_SOURCE -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all
    -I$OUT/inc -I. -I$U/libmedia -I$U/libbrowser -Iapps/keiland/include"
compile() {
	compile_warnings=$1
	shift
	for file in $@; do
		printf '%s\n' "$file"
	done | xargs -P 3 -I @SRC@ sh -c '"$1" $2 $3 -c "$5" -o "$4/$(printf %s "$5" | tr / -).o"' \
	    compile "$CC" "$(echo $flags)" "$compile_warnings" "$OUT/obj" @SRC@
}
compile "-Wall -Wextra -Werror -Wno-format-truncation" $strict || { echo "$name: FAIL (build)"; exit 2; }
compile -w $others || { echo "$name: FAIL (build)"; exit 2; }
objects=
for file in $strict $others; do
	objects="$objects $OUT/obj/$(printf %s "$file" | tr / -).o"
done
"$CC" -fsanitize=address,undefined $objects -lvulkan -lpthread -ldl -lm -o "$OUT/$name" ||
	{ echo "$name: FAIL (build)"; exit 2; }

timeout 900 "$OUT/$name" "$work"
