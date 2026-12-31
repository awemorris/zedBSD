#!/bin/sh
# Builds and runs tests/webm-stream-host-test.c: the push parser of WebM
# (mediafile/webm-stream.c) under ASan and UBSan, on bytes the test builds and
# on files that ffmpeg makes, which are compared with the file's reader
# (mediafile's mkv.c).
#
#   sh tests/webm-stream-host-test.sh [OUTDIR]
#
# The last line is `webm-stream-host-test: PASS (N checks)` or FAIL; exits 2
# if it cannot build.  Needs ffmpeg with libopus and libvpx.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/webm-stream-host-test}
CC=${CC:-cc}
name=webm-stream-host-test

mkdir -p "$OUT/inc/uapi" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2
cp "$ROOT"/include/uapi/*.h "$OUT/inc/uapi/" || exit 2
work=$(mktemp -d "$OUT/run.XXXXXX") || exit 2

# made NAME OPTIONS...: a sound of a tone (and, for av.webm, a test picture).
made() {
	file=$1
	shift
	ffmpeg -v error -y "$@" "$work/$file" || exit 2
}

made opus.webm -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=3" -ac 2 -c:a libopus -f webm
made live.webm -f lavfi -i "sine=frequency=330:sample_rate=48000:duration=3" -ac 2 -c:a libopus -f webm -live 1
made av.webm -f lavfi -i "testsrc2=size=64x64:rate=30:duration=2" \
    -f lavfi -i "sine=frequency=550:sample_rate=48000:duration=2" -ac 2 \
    -c:v libvpx-vp9 -b:v 100k -c:a libopus -f webm

cd "$ROOT" || exit 2
M=userland/desktop/mediafile
sources="tests/webm-stream-host-test.c tests/webm-build.c $(ls $M/*.c) userland/desktop/libmedia/mp3/mp3-header.c userland/desktop/libmedia/flac/flac-header.c userland/desktop/libmedia/media-os-posix.c"
"$CC" -std=gnu17 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-format-truncation \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I"$OUT/inc" -I. -Iuserland/desktop/libmedia \
    $sources -o "$OUT/$name" || { echo "$name: FAIL (build)"; exit 2; }

timeout 900 "$OUT/$name" "$work"
