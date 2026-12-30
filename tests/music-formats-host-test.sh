#!/bin/sh
# Builds and runs tests/music-formats-host-test.c: Music's collection
# (library.c, tags.c) with the container readers (mediafile) and libmedia's
# sound decoders, under ASan and UBSan, on files that ffmpeg and a short
# Python program make: WAVE files of every sample form, rate and channel
# count Music plays, broken and cut ones, and an m4a and an mp4.  The test
# also asks the browser's media-type answers for WAVE.
#
#   sh tests/music-formats-host-test.sh [OUTDIR]
#
# The last line is `music-formats-host-test: PASS (N checks)` or FAIL; exits 2
# if it cannot build.  Needs ffmpeg and the Vulkan loader of the host.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/music-formats-host-test}
CC=${CC:-cc}
name=music-formats-host-test

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" "$OUT/inc/uapi" "$OUT/inc/vulkan" "$OUT/obj" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2
cp "$ROOT"/include/uapi/*.h "$OUT/inc/uapi/" || exit 2
cp "$ROOT/include/libc/vulkan/vulkan_zedbsd.h" "$OUT/inc/vulkan/" || exit 2
# vulkan_zedbsd.h reads vulkan_core.h beside it: the host's, as the Linux build does.
cp /usr/include/vulkan/vulkan_core.h /usr/include/vulkan/vk_platform.h "$OUT/inc/vulkan/" || exit 2
work=$(mktemp -d "$OUT/run.XXXXXX") || exit 2
mkdir -p "$work/library/broken" "$work/outside" "$work/refs" || exit 2

# One sine wave for each channel, of another pitch, at half of full scale.
signal() {
	signal_channels=$1
	signal_text=
	signal_index=0
	while [ "$signal_index" -lt "$signal_channels" ]; do
		signal_hz=$((300 + 110 * signal_index))
		signal_text="$signal_text${signal_text:+|}0.5*sin(2*PI*$signal_hz*t)"
		signal_index=$((signal_index + 1))
	done
	printf '%s' "$signal_text"
}

layout() {
	case "$1" in
	1) printf mono ;;
	2) printf stereo ;;
	3) printf 2.1 ;;
	4) printf quad ;;
	5) printf 5.0 ;;
	6) printf 5.1 ;;
	7) printf 6.1 ;;
	*) printf 7.1 ;;
	esac
}

# wav FILE CODEC CHANNELS RATE SECONDS
wav() {
	ffmpeg -v error -y -f lavfi -i "aevalsrc=$(signal "$3"):s=$4:d=$5:c=$(layout "$3")" \
	    -c:a "$2" -bitexact "$work/library/$1" || exit 2
	# The reference: the file's samples as ffmpeg reads them, its channels and rate kept.
	ffmpeg -v error -y -i "$work/library/$1" -f f32le "$work/refs/$1.f32" || exit 2
	if [ "$4" -ne 48000 ]; then
		ffmpeg -v error -y -i "$work/library/$1" -ar 48000 -f f32le "$work/refs/$1.48000.f32" || exit 2
	fi
}

wav take1.wav pcm_s16le 2 48000 3
wav UPPER.WAV pcm_s16le 1 8000 0.5
wav u8-mono.wav pcm_u8 1 44100 0.5
wav s24-96k.wav pcm_s24le 2 96000 0.5
wav s32-22k.wav pcm_s32le 2 22050 0.5
wav f32-176k.wav pcm_f32le 2 176400 0.5
wav s16-192k.wav pcm_s16le 2 192000 0.5
for channels in 3 4 5 6 7 8; do
	wav "ch$channels.wav" pcm_s16le "$channels" 48000 0.25
done
wav high.wav pcm_s16le 2 384000 0.1
ffmpeg -v error -y -i "$work/library/s16-192k.wav" -ar 8000 -f f32le "$work/refs/s16-192k.wav.8000.f32" || exit 2
# The same rate, two channels of 16 bits: the bytes ffmpeg writes.
ffmpeg -v error -y -i "$work/library/take1.wav" -ar 48000 -ac 2 -f s16le "$work/refs/take1.wav.s16" || exit 2
ffmpeg -v error -y -f lavfi -i "aevalsrc=$(signal 2):s=48000:d=1:c=stereo" -c:a aac -metadata title="Tagged Song" \
    -metadata artist="Tagged Artist" "$work/library/tagged.m4a" || exit 2
ffmpeg -v error -y -f lavfi -i "aevalsrc=$(signal 2):s=48000:d=1:c=stereo" -c:a aac "$work/library/plain.mp4" || exit 2
cp "$work/library/u8-mono.wav" "$work/outside/drop.wav" || exit 2

# The broken and cut files.
/usr/bin/python3 -I - "$work/library/broken" <<'EOF' || exit 2
import struct, sys

folder = sys.argv[1]

def chunk(name, payload, size=None):
    if size is None:
        size = len(payload)
    return name + struct.pack('<I', size) + payload

def fmt(channels=1, rate=8000, align=2, bits=16, size=None):
    return chunk(b'fmt ', struct.pack('<HHIIHH', 1, channels, rate, (rate * align) & 0xffffffff, align, bits), size)

def riff(*parts, form=b'WAVE'):
    body = form + b''.join(parts)
    return b'RIFF' + struct.pack('<I', len(body)) + body

samples = b''.join(struct.pack('<h', (i % 100) * 200 - 10000) for i in range(200))
data = chunk(b'data', samples)
base = riff(fmt(), data)

def write(name, content):
    with open(folder + '/' + name, 'wb') as output:
        output.write(content)

for length in range(201):
    write('trunc-%03d.wav' % length, base[:length])
write('data-huge.wav', riff(fmt(), chunk(b'data', samples, 0xffffffff)))
write('data-zero.wav', riff(fmt(), chunk(b'data', samples, 0)))
write('fmt-huge.wav', riff(fmt(size=0xffffffff), data))
write('junk-huge.wav', riff(chunk(b'JUNK', b'', 0xffffffff), fmt(), data))
write('align0.wav', riff(fmt(align=0), data))
write('ch0.wav', riff(fmt(channels=0, align=0), data))
write('ch9.wav', riff(fmt(channels=9, align=18), data))
write('rate0.wav', riff(fmt(rate=0), data))
write('ratemax.wav', riff(fmt(rate=0xffffffff), data))
write('nofmt.wav', riff(data))
write('odd.wav', riff(chunk(b'JUNK', b'abc') + b'\0', fmt(), data))
write('text.wav', b'this is no sound, only words in a file\n')
write('avi.wav', riff(fmt(), data, form=b'AVI '))
EOF

cd "$ROOT" || exit 2
U=userland/desktop
list() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$ROOT/$1" | grep -o 'userland/[^ \\]*\.c'
}

# The sources the changes are in are compiled with every warning an error, the others as they are.
strict="$U/music/library.c $U/music/tags.c $U/music/tags-id3.c $U/music/tags-flac.c $U/libbrowser/base/media-type.c tests/music-formats-host-test.c
    $U/libmedia/audio/sound.c $U/libmedia/pcm/pcm.c $(ls $U/mediafile/*.c)"
others=
for file in $(list $U/libmedia/sources.mk LIBMEDIA_SOURCES) $U/libmedia/media-os-posix.c; do
	case " $(echo $strict) " in
	*" $file "*) ;;
	*) others="$others $file" ;;
	esac
done

flags="-std=gnu17 -D_GNU_SOURCE -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all
    -I$OUT/inc -I. -I$U/music -I$U/libmedia -I$U/libbrowser"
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

timeout 600 "$OUT/$name" "$work"
