#!/bin/sh
# Checks, under ASan and UBSan, that libmedia reads how an MP4's track header
# turns a video and gives its pictures turned: the turn of whole, fragmented
# and pushed files, the matrices that are no turn, and the pictures' size,
# aspect, planes, scaled pixels, corners and the engine's status, and the
# pictures of the applications' decoder adapter with a software decoder.
# Needs ffmpeg.
# Last line: media-turn-host-test: PASS or FAIL.
#   sh tests/media-turn-host-test.sh [OUT]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
if [ $# -ge 1 ]; then
	case "$1" in
	/*) OUT=$1 ;;
	*) OUT=$PWD/$1 ;;
	esac
else
	OUT=$ROOT/build/tests/media-turn
fi
CC=${CC:-cc}
name=media-turn-host-test
command -v ffmpeg >/dev/null 2>&1 || { echo "$name: FAIL (no ffmpeg)"; exit 1; }
mkdir -p "$OUT/media" "$OUT/include" "$ROOT/build/tmp" || exit 1
TMPDIR=${TMPDIR:-$ROOT/build/tmp}
export TMPDIR

# The picture's corners: red top left, green top right, blue bottom right,
# white bottom left.  a43 and b43 have 4:3 samples.
picture="color=c=black:s=320x180:r=10:d=2"
picture="$picture,drawbox=x=0:y=0:w=80:h=45:c=red:t=fill"
picture="$picture,drawbox=x=240:y=0:w=80:h=45:c=green:t=fill"
picture="$picture,drawbox=x=240:y=135:w=80:h=45:c=blue:t=fill"
picture="$picture,drawbox=x=0:y=135:w=80:h=45:c=white:t=fill"
media=$OUT/media
ffmpeg -v error -y -f lavfi -i "$picture" -threads 4 -c:v libx264 -g 10 -pix_fmt yuv420p "$media/base.mp4" &&
ffmpeg -v error -y -f lavfi -i "$picture,setsar=4/3" -threads 4 -c:v libx264 -g 10 -pix_fmt yuv420p "$media/a43.mp4" &&
ffmpeg -v error -y -display_rotation 270 -i "$media/a43.mp4" -c copy "$media/b43.mp4" ||
	{ echo "$name: FAIL (media)"; exit 1; }
for rotation in 0 90 180 270; do
	ffmpeg -v error -y -display_rotation $rotation -i "$media/base.mp4" -c copy "$media/r$rotation.mp4" &&
	ffmpeg -v error -y -display_rotation $rotation -i "$media/base.mp4" -c copy \
		-movflags +frag_keyframe+empty_moov+default_base_moof "$media/f$rotation.mp4" ||
		{ echo "$name: FAIL (media)"; exit 1; }
done

# The headers of the tree's Vulkan, which libmedia is written against, in a
# directory of their own so that the C library's do not hide the host's.
if [ ! -e "$OUT/include/vulkan" ]; then
	ln -s "$ROOT/include/libc/vulkan" "$OUT/include/vulkan" || exit 1
fi
sources=$(cd "$ROOT" && printf 'include userland/desktop/libmedia/sources.mk\nall:\n\t@echo $(LIBMEDIA_SOURCES)\n' | make -s -f -)
[ -n "$sources" ] || { echo "$name: FAIL (sources)"; exit 1; }

# The test linked with the whole of libmedia and the applications' decoder
# adapter, whose libavcodec add-in the test stands in for.
# shellcheck disable=SC2086
if ! (cd "$ROOT" && "$CC" -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -I"$OUT/include" -idirafter include \
    tests/media-turn-host-test.c userland/desktop/media-app/decoder.c $sources -lm -lpthread -ldl -o "$OUT/$name"); then
	echo "$name: FAIL (build)"
	exit 1
fi

if ! UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 timeout 120 "$OUT/$name" "$media"; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
exit 0
