#!/bin/sh
# Checks, under ASan and UBSan (with the leak check), libmedia's VP9 back end
# (vp9/vkvideo-vp9.c) against a Vulkan Video runtime of the test's own, so no
# Vulkan library is needed: on streams ffmpeg's libvpx makes, on damaged
# copies of one, and on headers the test writes bit by bit.
# Needs ffmpeg with libvpx-vp9, and ffprobe.
# Last line: media-vp9-decoder-host-test: PASS or FAIL.
#   sh tests/media-vp9-decoder-host-test.sh [OUT]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
if [ $# -ge 1 ]; then
	case "$1" in
	/*) OUT=$1 ;;
	*) OUT=$PWD/$1 ;;
	esac
else
	OUT=$ROOT/build/tests/media-vp9-decoder
fi
CC=${CC:-cc}
name=media-vp9-decoder-host-test
command -v ffmpeg >/dev/null 2>&1 || { echo "$name: FAIL (no ffmpeg)"; exit 1; }
mkdir -p "$OUT/media" "$OUT/include" "$ROOT/build/tmp" || exit 1
TMPDIR=${TMPDIR:-$ROOT/build/tmp}
export TMPDIR
media=$OUT/media

# encode NAME SIZE PASSES OPTIONS...: a VP9 stream, and what ffprobe lists of
# its pictures.
encode() {
	encode_name=$1
	encode_size=$2
	encode_passes=$3
	shift 3
	set -- -f lavfi -i "testsrc2=s=$encode_size:r=30" -frames:v 60 -pix_fmt yuv420p -threads 3 \
	    -c:v libvpx-vp9 -b:v 600k -auto-alt-ref 1 -lag-in-frames 25 "$@"
	if [ "$encode_passes" -eq 2 ]; then
		timeout 600 ffmpeg -v error -y "$@" -pass 1 -passlogfile "$media/$encode_name" -f null /dev/null || return 1
		timeout 600 ffmpeg -v error -y "$@" -pass 2 -passlogfile "$media/$encode_name" "$media/$encode_name.ivf" || return 1
	else
		timeout 600 ffmpeg -v error -y "$@" "$media/$encode_name.ivf" || return 1
	fi
	timeout 300 ffprobe -v error -show_frames -select_streams v -show_entries frame=pts,width,height \
	    -of csv=p=0 "$media/$encode_name.ivf" | grep -o '^[0-9]*,[0-9]*,[0-9]*' >"$media/$encode_name.probe"
}

encode two-pass 640x360 2 -deadline good -cpu-used 4 -g 25 &&
encode one-pass 322x182 1 -deadline good -cpu-used 5 -g 10 &&
encode resilient 640x360 1 -deadline good -cpu-used 8 -error-resilient 1 ||
	{ echo "$name: FAIL (media)"; exit 1; }

# The headers of the tree's Vulkan, which libmedia is written against, in a
# directory of their own so that the C library's do not hide the host's.
if [ ! -e "$OUT/include/vulkan" ]; then
	ln -s "$ROOT/include/libc/vulkan" "$OUT/include/vulkan" || exit 1
fi
sources=$(cd "$ROOT" && printf 'include userland/desktop/libmedia/sources.mk\nall:\n\t@echo $(filter-out %%/video/vkvideo-runtime.c,$(LIBMEDIA_SOURCES))\n' | make -s -f -)
[ -n "$sources" ] || { echo "$name: FAIL (sources)"; exit 1; }

# The test linked with the whole of libmedia but the runtime, which it is.
# shellcheck disable=SC2086
if ! (cd "$ROOT" && "$CC" -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -I"$OUT/include" -idirafter include \
    tests/media-vp9-decoder-host-test.c $sources -lm -lpthread -ldl -o "$OUT/$name"); then
	echo "$name: FAIL (build)"
	exit 1
fi

status=0
run() {
	UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 timeout 600 "$OUT/$name" "$@" >"$OUT/run.log" 2>&1 || status=1
	grep -v '^MEDIA ' "$OUT/run.log" | tail -n 45
}
run unit
for stream in two-pass one-pass resilient; do
	run stream "$media/$stream.ivf" "$media/$stream.probe"
done
run damage "$media/two-pass.ivf"

if [ "$status" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
exit 0
