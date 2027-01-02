#!/bin/sh
# Checks the callers' side of keiland-preview --view (client.c, view-read.c and
# Linux's spawn.c), under AddressSanitizer and UBSan: pictures asked for and
# read back with the real helper, outputs that are not views from a fake one,
# and no helper at all.
#   sh tests/preview-view-client-host-test.sh [BUILD_DIR]
# The pictures are made with the host's PIL (/usr/bin/python3).
# Last line: preview-view-client-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
. tests/preview-view-helper.sh
name=preview-view-client-host-test
out="${1:-$(pwd -P)/build/tmp/$name}"
P=userland/desktop/preview
mkdir -p "$out/pictures" "$out/fake" "$out/inputs" "$out/runtime" || exit 1
# The temporary files of the callers' side go under the build directory.
XDG_RUNTIME_DIR="$out/runtime"
export XDG_RUNTIME_DIR

fail()
{
	echo "$name: FAIL ($*)"
	exit 1
}

# The real helper, and the fake one, which has its name in a directory of its own.
preview_view_helper "$out" "$out/keiland-preview" . || { head -5 "$out/build.log"; fail "build of the helper"; }
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -I. tests/preview-view-client-fake.c \
    -o "$out/fake/keiland-preview" 2> "$out/build.log" ||
	{ head -5 "$out/build.log"; fail "build of the fake helper"; }

# The test, built for each place it looks for the helper.
build()
{
	${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -I. -DKEILAND_LIBEXECDIR="\"$2\"" tests/$name.c $P/client.c $P/view.c $P/view-read.c $P/linux/spawn.c \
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

def ihdr(width, height, interlace):
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, interlace))

# Transparent on the left, half transparent red on the right.
alpha = Image.new("RGBA", (300, 200), (0, 0, 0, 0))
alpha.paste((255, 0, 0, 128), (150, 0, 300, 200))
alpha.save(out + "/alpha.png")

photo = Image.new("RGB", (1200, 800))
photo.putdata([((x * 255) // 1200, (y * 255) // 800, (x ^ y) & 255) for y in range(800) for x in range(1200)])
photo.save(out + "/photo.jpg", quality=90)

# 12 million pixels.
big = Image.new("RGB", (4032, 3024), (20, 120, 200))
ImageDraw.Draw(big).rectangle((1000, 1000, 2999, 1999), fill=(200, 100, 20))
big.save(out + "/big12.png")

# Interlaced (Adam7), which the host's library does not write, and an interlace of no known kind.
rows = b""
for x0, y0, dx, dy in ((0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2)):
    for y in range(y0, 203, dy):
        rows += b"\0" + b"".join(bytes((x % 256, y % 256, 7, 255)) for x in range(x0, 301, dx))
body = chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")
open(out + "/interlaced.png", "wb").write(ihdr(301, 203, 1) + body)
open(out + "/unknown-interlace.png", "wb").write(ihdr(301, 203, 2) + body)

# Sixty frames: a bar that stays and a square that moves.
palette = [0, 0, 0, 220, 40, 30, 30, 180, 60, 40, 60, 210] + [90, 90, 90] * 252
frames = []
for i in range(60):
    frame = Image.new("P", (640, 360), 0)
    frame.putpalette(palette)
    draw = ImageDraw.Draw(frame)
    draw.rectangle((10, 10, 630, 40), fill=3)
    draw.rectangle((i * 10, 100, i * 10 + 39, 139), fill=1)
    frames.append(frame)
frames[0].save(out + "/anim.gif", save_all=True, append_images=frames[1:], duration=100, loop=0)

# Not pictures the program makes a view of.
open(out + "/words.txt", "wb").write(b"not a picture\n")
open(out + "/page.pdf", "wb").write(b"%PDF-1.4\n%%EOF\n")
P
mkdir -p "$out/pictures/folder" || fail "the folder"
[ -p "$out/pictures/fifo" ] || mkfifo "$out/pictures/fifo" || fail "the FIFO"

# What the helper writes when it is run by itself, which the reading must give back.
for input in alpha.png photo.jpg interlaced.png anim.gif big12.png; do
	timeout 60 "$out/keiland-preview" --view < "$out/pictures/$input" > "$out/pictures/$input.view" || fail "--view of $input"
done
timeout 60 "$out/keiland-preview" --width=512 --height=512 < "$out/pictures/alpha.png" > "$out/pictures/alpha.png.ppm" ||
	fail "the preview of alpha.png"

# The words the fake helper is given.
for word in nothing tiny header short long magic size frames delays view-side view-all picture sleep; do
	printf '%s\n' "$word" > "$out/inputs/$word" || fail "input $word"
done

bad=0
timeout 150 "$out/test-real" real "$out/pictures" || { echo "NG real"; bad=1; }
timeout 150 "$out/test-fake" fake "$out/inputs" || { echo "NG fake"; bad=1; }
timeout 60 "$out/test-missing" missing "$out/pictures" || { echo "NG missing"; bad=1; }

[ "$bad" -eq 0 ] || fail "see NG above"
echo "$name: PASS"
