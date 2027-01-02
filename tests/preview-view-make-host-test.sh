#!/bin/sh
# Checks keiland-preview --view on PNG, JPEG and GIF files: the helper, built as
# a static program confined by seccomp, writes the view; every pixel of every
# level or frame, and every delay, is compared with what Image Viewer's own loading of ORIGIN makes of the
# same file, and the previews without --view with ORIGIN's program.
#   sh tests/preview-view-make-host-test.sh [BUILD_DIR]
# The pictures are made with the host's PIL (/usr/bin/python3).
# Last line: preview-view-make-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
. tests/preview-view-helper.sh
name=preview-view-make-host-test
out="${1:-$(pwd -P)/build/tmp/$name}"
# The revision whose loading and previews are compared with.
ORIGIN=505800339b
mkdir -p "$out/origin" || exit 1

fail()
{
	echo "$name: FAIL ($*)"
	exit 1
}

# The sources of ORIGIN's viewer loading and preview program.
git archive "$ORIGIN" userland/desktop/preview userland/desktop/picture userland/desktop/photos \
    userland/desktop/imageview | tar -x -C "$out/origin" || fail "no sources of $ORIGIN"

# The helper, ORIGIN's, and a test build that tries a call the confinement refuses.
preview_view_helper "$out" "$out/keiland-preview" . || { head -5 "$out/build.log"; fail build; }
preview_view_helper "$out" "$out/keiland-preview-origin" "$out/origin" || { head -5 "$out/build.log"; fail "build of origin"; }
preview_view_helper "$out" "$out/keiland-preview-escape" . -DPREVIEW_TEST_ESCAPE=1 || { head -5 "$out/build.log"; fail "build of escape"; }

# The comparing program, with ORIGIN's loading.
${CLANG:-clang} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -I"$out/origin/userland/desktop/imageview" -I. -I"$out/include" \
    tests/$name.c userland/desktop/preview/view.c \
    "$out/origin/userland/desktop/imageview/image.c" "$out/origin/userland/desktop/picture/picture.c" \
    userland/desktop/libpng/*.c userland/desktop/libjpeg/*.c userland/desktop/libjpeg/parts/*.c userland/desktop/libgif/*.c \
    userland/base/libz/*.c -lm -o "$out/test" 2> "$out/build.log" ||
	{ head -5 "$out/build.log"; fail "build of the comparing program"; }

# The pictures.
/usr/bin/python3 -I - "$out" <<'P' || fail "pictures"
import io
import struct
import sys
import zlib
from PIL import Image, ImageDraw

out = sys.argv[1]

def chunk(kind, body):
    return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))

def ihdr(width, height, interlace=0):
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, interlace))

def pixel(x, y):
    return bytes(((x * 7) % 256, (y * 5) % 256, (x + y) % 256, (x * 3 + y) % 256))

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
for turn in range(1, 9):
    exif = Image.Exif()
    exif[0x0112] = turn
    gradient(64, 32).save(out + "/turn%d.jpg" % turn, exif=exif, quality=95)
Image.new("CMYK", (40, 30), (10, 200, 90, 30)).save(out + "/cmyk.jpg")
Image.new("RGBA", (1, 1), (200, 100, 50, 77)).save(out + "/one.png")
gradient(80, 60).save(out + "/still.gif")

# Over the most pixels of a view: a PNG (halved) and a JPEG (read scaled down).
Image.new("L", (8200, 8200), 90).save(out + "/big.png")
Image.new("L", (12000, 6000), 90).save(out + "/huge.jpg")

# Interlaced (Adam7), which the host's library does not write.
width, height = 301, 203
rows = b""
for x0, y0, dx, dy in ((0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2)):
    for y in range(y0, height, dy):
        rows += b"\0" + b"".join(pixel(x, y) for x in range(x0, width, dx))
body = chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")
open(out + "/interlaced.png", "wb").write(ihdr(width, height, 1) + body)
open(out + "/unknown-interlace.png", "wb").write(ihdr(width, height, 2) + body)

# A size over a side, and one over the pixels.
open(out + "/wide.png", "wb").write(ihdr(40000, 10))
open(out + "/many.png", "wb").write(ihdr(20000, 10000) + chunk(b"IDAT", zlib.compress(b"\0")) + chunk(b"IEND", b""))

# Cut short.
whole = open(out + "/alpha.png", "rb").read()
open(out + "/cut.png", "wb").write(whole[:len(whole) // 2])
whole = open(out + "/photo.jpg", "rb").read()
open(out + "/cut.jpg", "wb").write(whole[:len(whole) // 2])
open(out + "/cut-header.jpg", "wb").write(whole[:12])

# Not for a view.
text = b"BT /F 40 Tf 20 100 Td (Page) Tj ET"
objects = [b"<</Type/Catalog/Pages 2 0 R>>", b"<</Type/Pages/Kids[3 0 R]/Count 1>>",
           b"<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 200]/Contents 4 0 R/Resources<</Font<</F 5 0 R>>>>>>",
           b"<</Length %d>>stream\n" % len(text) + text + b"\nendstream",
           b"<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>"]
data = b"%PDF-1.4\n"
places = []
for number, part in enumerate(objects, 1):
    places.append(len(data))
    data += b"%d 0 obj\n" % number + part + b"\nendobj\n"
start = len(data)
data += b"xref\n0 6\n0000000000 65535 f \n" + b"".join(b"%010d 00000 n \n" % place for place in places)
data += b"trailer<</Size 6/Root 1 0 R>>\nstartxref\n%d\n%%%%EOF\n" % start
open(out + "/page.pdf", "wb").write(data)
open(out + "/plain.ppm", "wb").write(b"P6\n2 1\n255\n\1\2\3\4\5\6")
open(out + "/words.txt", "wb").write(b"not a picture\n")
open(out + "/empty", "wb").write(b"")

# Animated GIFs of PIL's: indexed frames with colour 0 transparent.
palette = [0, 0, 0, 220, 40, 30, 30, 180, 60, 40, 60, 210] + [90, 90, 90] * 252

def frame(size, boxes):
    picture = Image.new("P", size, 0)
    picture.putpalette(palette)
    draw = ImageDraw.Draw(picture)
    for box, colour in boxes:
        draw.rectangle(box, fill=colour)
    return picture

def animate(name, frames, **arguments):
    frames[0].save(out + "/" + name, save_all=True, append_images=frames[1:], **arguments)

animate("anim.gif", [frame((640, 360), [((10, 10, 630, 40), 3), ((i * 10, 100, i * 10 + 39, 139), 1)]) for i in range(60)],
        duration=100, loop=0)
animate("dispose.gif", [frame((200, 150), [((i * 12, i * 8, i * 12 + 50, i * 8 + 40), i % 3 + 1), ((100, 100, 120, 120), 2)]) for i in range(12)],
        duration=[30, 40, 50] * 4, disposal=[1, 2, 3] * 4, transparency=0, loop=0)
frame((300, 200), [((50, 40, 250, 160), 1)]).save(out + "/clear.gif", transparency=0)
animate("over.gif", [frame((400, 400), [(((i % 100) * 4, (i // 100) * 4, (i % 100) * 4 + 3, (i // 100) * 4 + 3), 1)]) for i in range(450)],
        duration=50)
animate("side.gif", [frame((320, 240), [((i * 30, i * 20, i * 30 + 60, i * 20 + 60), i % 3 + 1)]) for i in range(8)],
        duration=60)

# GIFs written here, for what PIL does not let be chosen: places, delays and a
# frame with no control block.  The pixels are codes of their own (a clear
# code before the table grows), 9 bits each.
def lzw(pixels):
    codes = []
    for number, value in enumerate(pixels):
        if number % 250 == 0:
            codes.append(256)
        codes.append(value)
    codes.append(257)
    bits = 0
    count = 0
    data = bytearray()
    for code in codes:
        bits |= code << count
        count += 9
        while count >= 8:
            data.append(bits & 255)
            bits >>= 8
            count -= 8
    if count:
        data.append(bits)
    blocks = b"".join(bytes([len(data[at:at + 255])]) + data[at:at + 255] for at in range(0, len(data), 255))
    return b"\x08" + blocks + b"\0"

# An image: its place and size, its colour indexes, and its control block
# (disposal, delay in hundredths, transparent index or None) or None.
def image(left, top, width, height, pixels, control):
    data = b""
    if control is not None:
        disposal, delay, clear = control
        data += struct.pack("<BBBBHBB", 0x21, 0xf9, 4, (disposal << 2) | (clear is not None), delay, clear or 0, 0)
    return data + struct.pack("<BHHHHB", 0x2c, left, top, width, height, 0) + lzw(pixels)

def gif(name, width, height, images, trailer=b";"):
    colours = bytes((0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255))
    data = b"GIF89a" + struct.pack("<HHBBB", width, height, 0x81, 0, 0) + colours + b"".join(images) + trailer
    open(out + "/" + name, "wb").write(data)

def block(width, height, colour, clear=None):
    return [colour if clear is None or (x + y) % 3 else clear for y in range(height) for x in range(width)]

gif("places.gif", 40, 30, [
    image(0, 0, 40, 30, block(40, 30, 3), (1, 5, None)),
    image(5, 4, 10, 8, block(10, 8, 1, 0), (2, 5, 0)),
    image(20, 10, 15, 12, block(15, 12, 2, 0), (3, 5, 0)),
    image(35, 25, 12, 9, block(12, 9, 1), (2, 5, None)),
    image(2, 2, 6, 6, block(6, 6, 2), None),
    image(0, 0, 8, 8, block(8, 8, 1, 0), (1, 5, 0)),
])
small = [image(0, 0, 4, 3, block(4, 3, colour), (1, delay, None)) for colour, delay in ((1, 0), (2, 1), (3, 2), (1, 6000))]
gif("delays.gif", 4, 3, small)

# Refused: cut short, no image, screens that are not decoded.
whole = open(out + "/anim.gif", "rb").read()
open(out + "/cut.gif", "wb").write(whole[:len(whole) // 2])
gif("no-trailer.gif", 4, 3, small, b"")
gif("none.gif", 4, 3, [])
one = [image(0, 0, 1, 1, [1], None)]
gif("zero.gif", 0, 0, one)
gif("wide.gif", 40000, 1, one)
gif("many.gif", 16000, 9000, one)

# The most frames a view holds, and one more.
dot = image(0, 0, 1, 1, [1], (1, 5, None))
gif("frames-most.gif", 1, 1, [dot] * 16384)
gif("frames-more.gif", 1, 1, [dot] * 16385)

# Large screens of one colour, the image's blocks encoded by PIL and repeated.
def large(name, width, height, count):
    buffer = io.BytesIO()
    Image.new("P", (width, height), 1).save(buffer, "GIF")
    data = buffer.getvalue()
    at = 13
    if data[10] & 0x80:
        at += 3 << ((data[10] & 7) + 1)
    head = data[:at]
    while data[at] == 0x21:
        at += 2
        while data[at]:
            at += data[at] + 1
        at += 1
    assert data[at] == 0x2c and data[-1] == 0x3b
    open(out + "/" + name, "wb").write(head + data[at:-1] * count + b";")

large("long.gif", 4000, 4000, 20)
large("vast.gif", 8000, 8000, 1)

# A small screen whose frames are large, all but their corner off it: the
# reading needs far more memory than the first frame shown.
large("spill.gif", 4000, 4000, 20)
with open(out + "/spill.gif", "r+b") as spill:
    spill.seek(6)
    spill.write(struct.pack("<HH", 100, 80))
P

# One byte over the largest input of a view.
printf '\211PNG\r\n\032\n' > "$out/long.png" && truncate -s 201326593 "$out/long.png" || fail "the long input"

bad=0
ng()
{
	echo "NG $*"
	bad=1
}

# view INPUT [ARGUMENT...]: runs the helper into INPUT.view and gives its status.
view()
{
	view_input=$1
	shift
	timeout 60 "$out/keiland-preview" --view "$@" < "$out/$view_input" > "$out/$view_input.view"
}

# same INPUT BYTES W H FW FH: the view of INPUT is BYTES long and holds the loaded picture.
same()
{
	view "$1" || { ng "$1: status $?"; return; }
	length=$(stat -c %s "$out/$1.view")
	[ "$length" -eq "$2" ] || ng "$1: length $length, expected $2"
	"$out/test" same "$out/$1.view" "$out/$1" 0 "$3" "$4" "$5" "$6" || ng "$1: not the loaded picture"
}

# status EXPECTED INPUT [ARGUMENT...]: the helper with --view ends with EXPECTED.
status()
{
	expected=$1
	shift
	view "$@"
	got=$?
	[ "$got" -eq "$expected" ] || ng "$*: status $got, expected $expected"
}

# The lengths are 64 and 4 bytes a pixel of each level, halved until neither side is over 256.
same alpha.png 300064 300 200 300 200
same photo.jpg 5100064 1200 800 1200 800
for turn in 1 2 3 4; do
	same turn$turn.jpg 8256 64 32 64 32
done
for turn in 5 6 7 8; do
	same turn$turn.jpg 8256 32 64 32 64
done
same cmyk.jpg 4864 40 30 40 30
same one.png 68 1 1 1 1
same interlaced.png 306084 301 203 301 203

# Over 64 Mi pixels: halved (a PNG) or read scaled down (a JPEG).
view big.png || ng "big.png: status $?"
"$out/test" same "$out/big.png.view" "$out/big.png" 0 4100 4100 8200 8200 || ng "big.png: not the loaded picture"
view huge.jpg || ng "huge.jpg: status $?"
"$out/test" shape "$out/huge.jpg.view" 6000 3000 12000 6000 6 || ng "huge.jpg: shape"

# The longest side asked: halved twice.
if timeout 60 "$out/keiland-preview" --view --side=500 < "$out/photo.jpg" > "$out/side.view"; then
	length=$(stat -c %s "$out/side.view")
	[ "$length" -eq 300064 ] || ng "--side=500: length $length"
	"$out/test" same "$out/side.view" "$out/photo.jpg" 500 300 200 1200 800 || ng "--side=500: not the loaded picture"
else
	ng "--side=500: status $?"
fi

# Cut short: refused where the viewer refuses it, else the same pixels.
for input in cut.png cut.jpg cut-header.jpg; do
	if "$out/test" loads "$out/$input"; then
		view "$input" || { ng "$input: status $?"; continue; }
		case $input in
		cut.png) set -- 300 200 ;;
		*) set -- 1200 800 ;;
		esac
		"$out/test" same "$out/$input.view" "$out/$input" 0 "$1" "$2" "$1" "$2" || ng "$input: not the loaded picture"
		echo "$input: shown as the viewer shows it"
	else
		status 2 "$input"
		echo "$input: refused"
	fi
done

# What is refused.
status 6 unknown-interlace.png
status 1 page.pdf
status 1 plain.ppm
status 1 words.txt
status 1 empty
status 3 wide.png
status 3 many.png
status 3 long.png

# A GIF of one frame: a still picture and its levels.
same still.gif 19264 80 60 80 60
same clear.gif 300064 300 200 300 200

# moving INPUT BYTES W H FW FH FRAMES [SIDE]: the view of INPUT is BYTES long and holds the loaded frames.
moving()
{
	side=${8:-0}
	if [ "$side" -eq 0 ]; then
		view "$1" || { ng "$1: status $?"; return; }
	else
		view "$1" --side="$side" || { ng "$1: status $?"; return; }
	fi
	length=$(stat -c %s "$out/$1.view")
	[ "$length" -eq "$2" ] || ng "$1: length $length, expected $2"
	"$out/test" frames "$out/$1.view" "$out/$1" "$side" "$3" "$4" "$5" "$6" "$7" || ng "$1: not the loaded frames"
}

# An animation: 64, 4 bytes a delay, and 4 bytes a pixel of every frame.
moving anim.gif 55296304 640 360 640 360 60
moving dispose.gif 1440112 200 150 200 150 12
moving places.gif 28888 40 30 40 30 6
moving side.gif 153696 80 60 320 240 8 100
moving frames-most.gif 131136 1 1 1 1 16384

# The delays: none and 10 ms are taken for 100 ms, 20 ms and 60 s are kept.
view delays.gif || ng "delays.gif: status $?"
"$out/test" delays "$out/delays.gif.view" 100 100 20 60000 || ng "delays.gif: delays"

# More than 256 MiB of frames (288 000 000 bytes), or more than 16384 frames: the first only.
same over.gif 800064 400 400 400 400
same frames-more.gif 68 1 1 1 1

# What is refused.
for input in cut.gif no-trailer.gif none.gif; do
	if "$out/test" loads "$out/$input"; then
		ng "$input: the viewer loads it"
	fi
	status 2 "$input"
done
status 3 zero.gif
status 3 wide.gif
status 3 many.gif

# Memory running out, while the frames are read or the screen is made: the first frame alone, or
# the status for no memory, and never a signal.
view long.gif || ng "long.gif: status $?"
"$out/test" shape "$out/long.gif.view" 4000 4000 4000 4000 5 || ng "long.gif: shape"
for input in long.gif vast.gif; do
	(ulimit -v 200000 && exec timeout 60 "$out/keiland-preview" --view < "$out/$input" > "$out/$input.limited")
	got=$?
	echo "$input under the memory limit: status $got"
	if [ "$got" -eq 0 ]; then
		case $input in
		long.gif) "$out/test" shape "$out/$input.limited" 4000 4000 4000 4000 5 || ng "$input limited: shape" ;;
		*) "$out/test" shape "$out/$input.limited" 8000 8000 8000 8000 6 || ng "$input limited: shape" ;;
		esac
	elif [ "$got" -ne 4 ]; then
		ng "$input under the memory limit: status $got"
	fi
done

# The frames of spill.gif fit the limit of a view, so all are kept when they can be
# read; when memory runs out in the reading, the first is a still picture.
view spill.gif || ng "spill.gif: status $?"
"$out/test" frames "$out/spill.gif.view" "$out/spill.gif" 0 100 80 100 80 20 || ng "spill.gif: not the loaded frames"
(ulimit -v 200000 && exec timeout 60 "$out/keiland-preview" --view < "$out/spill.gif" > "$out/spill.gif.limited")
got=$?
if [ "$got" -eq 0 ]; then
	"$out/test" shape "$out/spill.gif.limited" 100 80 100 80 1 || ng "spill.gif limited: shape"
else
	ng "spill.gif under the memory limit: status $got"
fi

# The arguments that do not go together.
status 64 alpha.png --width=5
status 64 alpha.png --fit=contain
status 64 alpha.png --info
status 64 alpha.png --side=0
status 64 alpha.png --side=32769
timeout 60 "$out/keiland-preview" --side=5 < "$out/alpha.png" > "$out/side5.out"
got=$?
[ "$got" -eq 64 ] || ng "--side=5 alone: status $got"

# A test build's escape ends the process on the way of a view too (SIGSYS).
timeout 60 "$out/keiland-preview-escape" --view --test-escape=socket < "$out/alpha.png" > "$out/escape.out" 2>/dev/null
got=$?
[ "$got" -eq 159 ] || ng "--view --test-escape=socket: status $got"

# The previews are ORIGIN's.
for input in alpha.png photo.jpg still.gif clear.gif anim.gif page.pdf; do
	timeout 60 "$out/keiland-preview" --width=128 --height=128 < "$out/$input" > "$out/$input.ppm" || ng "$input preview: status $?"
	timeout 60 "$out/keiland-preview-origin" --width=128 --height=128 < "$out/$input" > "$out/$input.origin.ppm" || ng "$input origin preview: status $?"
	cmp -s "$out/$input.ppm" "$out/$input.origin.ppm" || ng "$input preview differs"
	[ -s "$out/$input.ppm" ] || ng "$input preview empty"
done

[ "$bad" -eq 0 ] || fail "see NG above"
echo "$name: PASS"
