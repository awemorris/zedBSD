#!/bin/sh
# Checks Image Viewer's loading through keiland-preview (image.c): what it reads
# of PNG, JPEG and GIF files is compared with what the loading of ORIGIN, which
# decoded them itself, reads of the same files; refusals and endings of the
# helper are checked with a fake one, and the viewer's side refers to no decoder.
#   sh tests/imageview-load-host-test.sh [BUILD_DIR]
# The pictures are made with the host's PIL (/usr/bin/python3).
# Last line: imageview-load-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
. tests/preview-view-helper.sh
name=imageview-load-host-test
out="${1:-$(pwd -P)/build/tmp/$name}"
# The revision whose loading decoded the files in the viewer's process.
ORIGIN=67db5e06f8
P=userland/desktop/preview
I=userland/desktop/imageview
mkdir -p "$out/origin" "$out/objects" "$out/pictures" "$out/fake" "$out/inputs" "$out/dumps" "$out/runtime" || exit 1
# The temporary files of the callers' side go under the build directory.
XDG_RUNTIME_DIR="$out/runtime"
export XDG_RUNTIME_DIR

fail()
{
	echo "$name: FAIL ($*)"
	exit 1
}

# ORIGIN's viewer and its picture decoding.
git archive "$ORIGIN" $I userland/desktop/picture | tar -x -C "$out/origin" || fail "no sources of $ORIGIN"

# The real helper, and the fake one, which has its name in a directory of its own.
preview_view_helper "$out" "$out/keiland-preview" . || { head -5 "$out/build.log"; fail "build of the helper"; }
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -I. tests/imageview-load-fake.c \
    -o "$out/fake/keiland-preview" 2> "$out/build.log" ||
	{ head -5 "$out/build.log"; fail "build of the fake helper"; }

# The viewer's side of the loading now and at ORIGIN, as programs that write what they read.
CFLAGS="-std=gnu17 -D_GNU_SOURCE -O2 -Wall -Wextra -Werror -Wno-format-truncation"
${CC:-cc} $CFLAGS -DDUMP_ORIGIN -I"$out/origin/$I" -I. -I"$out/include" tests/imageview-load-dump.c \
    "$out/origin/$I/image.c" "$out/origin/userland/desktop/picture/picture.c" \
    userland/desktop/libpng/*.c userland/desktop/libjpeg/*.c userland/desktop/libjpeg/parts/*.c userland/desktop/libgif/*.c \
    userland/base/libz/*.c -lm -o "$out/dump-origin" 2> "$out/build.log" ||
	{ head -5 "$out/build.log"; fail "build of ORIGIN's loading"; }
${CC:-cc} $CFLAGS -I$I -I. -DKEILAND_LIBEXECDIR="\"$out\"" tests/imageview-load-dump.c \
    $I/image.c $P/client.c $P/view.c $P/view-read.c $P/linux/spawn.c -o "$out/dump" 2> "$out/build.log" ||
	{ head -5 "$out/build.log"; fail "build of the loading"; }

# The checks, built for each place the loading looks for its helper.
build()
{
	${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-format-truncation \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -I. -DKEILAND_LIBEXECDIR="\"$2\"" tests/$name.c $I/image.c $P/client.c $P/view.c $P/view-read.c $P/linux/spawn.c \
	    -o "$out/test-$1" 2> "$out/build.log" || { head -5 "$out/build.log"; fail "build of $1"; }
}

build real "$out"
build fake "$out/fake"
build missing "$out/none"

# The pictures.
/usr/bin/python3 -I - "$out/pictures" <<'P' || fail "pictures"
import struct
import sys
import zlib
from PIL import Image, ImageDraw

out = sys.argv[1]

def chunk(kind, body):
    return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))

def ihdr(width, height, interlace=0):
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, interlace))

# Transparent on the left, half transparent red on the right.
alpha = Image.new("RGBA", (300, 200), (0, 0, 0, 0))
alpha.paste((255, 0, 0, 128), (150, 0, 300, 200))
alpha.save(out + "/alpha.png")

# Gradients, so that a pixel in a wrong place shows.
def gradient(width, height):
    picture = Image.new("RGB", (width, height))
    picture.putdata([((x * 255) // width, (y * 255) // height, (x ^ y) & 255) for y in range(height) for x in range(width)])
    return picture

gradient(1200, 800).save(out + "/photo.jpg", quality=90)
gradient(501, 333).save(out + "/odd.png")
for turn in range(1, 9):
    exif = Image.Exif()
    exif[0x0112] = turn
    gradient(640, 320).save(out + "/turn%d.jpg" % turn, exif=exif, quality=95)
gradient(80, 60).save(out + "/still.gif")
gradient(4032, 3024).save(out + "/big12.jpg", quality=90)

# Sixty frames: a bar that stays and a square that moves; some frames quicker than a browser shows.
palette = [0, 0, 0, 220, 40, 30, 30, 180, 60, 40, 60, 210] + [90, 90, 90] * 252
frames = []
for i in range(60):
    frame = Image.new("P", (640, 360), 0)
    frame.putpalette(palette)
    draw = ImageDraw.Draw(frame)
    draw.rectangle((10, 10, 630, 40), fill=3)
    draw.rectangle((i * 10, 100, i * 10 + 39, 139), fill=1)
    frames.append(frame)
durations = [10 if i % 7 == 0 else 100 + i for i in range(60)]
frames[0].save(out + "/anim.gif", save_all=True, append_images=frames[1:], duration=durations, loop=0)

# Files the viewer refuses.
open(out + "/words.txt", "wb").write(b"not a picture\n")
open(out + "/gif8.gif", "wb").write(b"GIF8xxxxxxxx")
open(out + "/damaged.png", "wb").write(ihdr(64, 64) + b"\0" * 32)
open(out + "/damaged.jpg", "wb").write(b"\xff\xd8\xff\xe0" + b"\0" * 64)
open(out + "/damaged.gif", "wb").write(b"GIF89a" + b"\0" * 8)
body = chunk(b"IDAT", zlib.compress((b"\0" + b"\0" * 1204) * 200)) + chunk(b"IEND", b"")
open(out + "/unknown-interlace.png", "wb").write(ihdr(301, 200, 2) + body)
open(out + "/huge-side.png", "wb").write(ihdr(40000, 2) + body)
P
mkdir -p "$out/pictures/folder" || fail "the folder"
[ -p "$out/pictures/fifo" ] || mkfifo "$out/pictures/fifo" || fail "the FIFO"
[ -f "$out/pictures/locked.png" ] || cp "$out/pictures/alpha.png" "$out/pictures/locked.png" || fail "the locked file"
chmod 000 "$out/pictures/locked.png" || fail "the locked file's mode"

bad=0

# Every picture read as ORIGIN read it, some with a longest side.
for case in alpha.png:0 odd.png:0 photo.jpg:0 still.gif:0 anim.gif:0 turn1.jpg:0 turn2.jpg:0 turn3.jpg:0 turn4.jpg:0 \
    turn5.jpg:0 turn6.jpg:0 turn7.jpg:0 turn8.jpg:0 big12.jpg:0 photo.jpg:300 odd.png:100 anim.gif:200 turn6.jpg:128; do
	picture=${case%:*}
	side=${case#*:}
	timeout 60 "$out/dump-origin" "$out/dumps/$picture.$side.origin" "$out/pictures/$picture" "$side" ||
		{ echo "NG $case: ORIGIN"; bad=1; continue; }
	timeout 60 "$out/dump" "$out/dumps/$picture.$side.new" "$out/pictures/$picture" "$side" ||
		{ echo "NG $case: now"; bad=1; continue; }
	cmp -s "$out/dumps/$picture.$side.origin" "$out/dumps/$picture.$side.new" || { echo "NG $case differs"; bad=1; }
done

printf 'same picture: %s (anim.gif: %s)\n' "$(ls "$out/dumps" | grep -c '\.new$')" \
    "$(head -7 "$out/dumps/anim.gif.0.new" | tr '\n' ' ')"

# The refusals, the endings of the helper, and no helper.
timeout 150 "$out/test-real" real "$out/pictures" || { echo "NG real"; bad=1; }
timeout 150 "$out/test-fake" fake "$out/inputs" || { echo "NG fake"; bad=1; }
timeout 60 "$out/test-missing" missing "$out/pictures" || { echo "NG missing"; bad=1; }

# The viewer's side of the loading refers to no decoder; ORIGIN's does.
decoders() { nm --undefined-only "$@" | grep -E ' U (png_|jpeg_|DGif)' | awk '{print $2}' | sort -u; }
for source in $I/image.c $P/client.c $P/view.c $P/view-read.c $P/linux/spawn.c; do
	object="$out/objects/$(basename "$source" .c).o"
	${CC:-cc} -std=gnu17 -D_GNU_SOURCE -I. -DKEILAND_LIBEXECDIR="\"$out\"" -c "$source" -o "$object" || fail "$source"
done
for source in "$out/origin/$I/image.c" "$out/origin/userland/desktop/picture/picture.c"; do
	object="$out/objects/origin-$(basename "$source" .c).o"
	${CC:-cc} -std=gnu17 -D_GNU_SOURCE -I. -I"$out/include" -c "$source" -o "$object" || fail "$source"
done
now=$(decoders "$out"/objects/image.o "$out"/objects/client.o "$out"/objects/view.o "$out"/objects/view-read.o "$out"/objects/spawn.o)
then=$(decoders "$out"/objects/origin-image.o "$out"/objects/origin-picture.o)
[ -z "$now" ] || { echo "NG decoder symbols: $now"; bad=1; }
for kind in png_ jpeg_ DGif; do
	echo "$then" | grep -q "^$kind" || { echo "NG ORIGIN has no $kind symbol"; bad=1; }
done

# How long a 12 million pixel JPEG takes, five times each.
printf 'ORIGIN  big12.jpg: '; timeout 60 "$out/dump-origin" --time "$out/pictures/big12.jpg" || bad=1
printf 'now     big12.jpg: '; timeout 60 "$out/dump" --time "$out/pictures/big12.jpg" || bad=1

[ "$bad" -eq 0 ] || fail "see NG above"
echo "$name: PASS"
